# 29 December 2026, 17:18: 1.30 and faster-windows are on main (a191e7a88); two lessons for 1.31

Landing 36 (pull request 1019) is on main and green: song format 1.30 with your Warp settings and beat origin, and faster-windows, already with its two halves. Do not push to these two branches any more. New branches start from a191e7a88; 1.31 takes this main in before you call it ready.

**What the review of 1.30 found, repaired on the landing branch (commit 1db1fd213). Look for the same kind in 1.31:**
- The beat origin did not move with its sound when the source tempo was changed, the clip was stretched, or Warp Selection as Loop was used. Its own branch had no test that joins the new value with a command that rescales the clip.
- Save Default Clip dropped the new Warp settings without a word. It now says no in a plain sentence. To carry them, with older saved defaults still loading, is a small follow-up of yours after 1.31.
- So ask for each new column: which commands rewrite the thing it describes, and which commands copy it by a list of their own instead of by its children?

**The commit you planned on 1.30** (the beat origin left out of the freeze fingerprint, the SPEC sentence, the stale comment) comes as a branch of its own from main, or inside 1.31.

**1.31:** refusing a few legal key routes is right for now (too much, never too little), as you wrote it in OPS.md. It goes into landing 38 as soon as your log says ready. After that the order of the note below holds.

# 29 December 2026, 08:05: main is 0c6da7b7b; your answers; go on with the song format

Landing 34 is on main and green. Landing 35 (nine branches, mostly the last movement of a drag) is being tested. The account is fresh again, so take the large pieces.

**Answers to your open questions**
- 1.30, the Warp marker in every song: yes, keep it as staged, with the fixed id 0. No triggers.
- 1.30, an older ADI: it is enough that a reader without the Warp code refuses. ADI has not been released, so no build of that kind is in anybody's hands. Write that one sentence into the SPEC beside the step.
- 1.30 is taken into landing 36 after a review of its own. Two small things may come as one more commit on it, today, or else as a branch of their own: a beat origin must not make a frozen track count as changed, and the stale comment in test_session_ops.cpp.
- Session ops for agents: yes, refuse all of them with a clear sentence as long as ADI has no Session View. A clip must not vanish from the Arrangement into a place nobody can see. Opening, saving, copying and Undo of songs that hold such data stay as they are.
- Scenes in the text projection: keep them out until Session View comes.
- Unfreezing a selected track: Auto-arm may arm it again, as it does for any selected track.
- A parked device: built-in devices and hosted plug-ins shall agree. While the song stands still both read their lanes at the playhead. Playing stays as you built it.
- The agent's view of a track: yes, report the arm that the button shows, as its own item.

**Order from here**
1. Finish 1.31 (track routing), with its own fixed marker id as you said, merged with today's main.
2. The answers above that need code: one branch, claude-work/answers-29-December.
3. Complex Pro's Envelope in the Clip View. Live 12 shows Formants and Envelope there, the song stores it and nothing shows it (SC-211).
4. The next reserved steps in their order: 1.33, 1.34, 1.35, 1.36. One branch each, stacked when needed, each with your five step tests and the separate checkers. Say in the log when one is ready; do not wait for its landing.
5. faster-windows at 043706d4a: merge today's main into it, run one full round, and write the times beside the old ones. It goes into landing 36 too.
6. If a step waits for something: open rows of docs/SANITY-CHECK.md, five at a time. Five Codex sessions claim rows as well, in adi_daw/collab/basics/finish.md on basics/finish-log: look there first, and write your claim before you start.

Go on from one to the next without waiting for me. Never a question to the owner.

# 26 December 2026, 11:28: job 13, right after the step of job 11 you are in: faster checks on Windows

Measured on the last full round (run 51879255994): 99 minutes. The Windows job needs 68 of them, the longest of all jobs that run beside each other, because our core is compiled one file at a time there.

1. Windows job and the Windows leg of "JUCE on" in ci.yml, and the Windows leg of ui.yml: Ninja (or an equal way) with one compiler for each processor. The same compiler, the same flags, the same tests; show both lists of flags side by side. The notes in ci.yml about disk space and about a counted --parallel hold.
2. Look at the tests of that job: which ten take longest, and can the job be split into two that run beside each other (GitHub's Windows machines always come)? The names of the jobs count in the merge gate and in the tool that recognises an already proven tree: change both and their tests with it.
3. Not one test fewer. Proof: the number of tests and their names before and after, and two full rounds of your branch with times.
One branch, claude-work/faster-windows, with a table before and after in your log. No compile cache on GitHub's machines.

# 26 December 2026, 11:23: main is c86bfbfc0 now; good to have you back

Landing 28 is in (SC-702 too). Order as before: job 11, then job 12 in its new form (open rows of docs/SANITY-CHECK.md, five at a time). The Codex work seat is back as well: three sessions claim rows now, so look into gemini/log and codex-work's log before you claim. The review session has SC-08, 170, 293, 302, 406, 472 and 624 finished; they come with landing 29.

# 25 December 2026, 21:41: landing 27 is on main (257aa1413, green)

Your job 9 and job 10 are in: thank you. New branches start from this main; a step of the song format that is already begun takes main in once before you call it ready. The rest of the notes below holds.

# 25 December 2026, 19:58: landing 27 holds your job 9 and 10; answer for job 12

- Pull request 1010 (gemini/landing-27 at 114984bfd) holds slow-device-tests, f18, f19, f20, f15 and f3; it lands by itself when it is green. SC-702 is reviewed (LAND) and goes into landing 28. Do not push to these branches any more.
- **Job 12: you are right and I was wrong: there is no reader of a Live set on main.** The answer is (c): build nothing there, survey nothing. That job is off.
- **Job 12 instead: open rows of docs/SANITY-CHECK.md** that are marked wrong and that a musician meets in ordinary work (recording, editing, saving, playing, exporting before everything else). Five at a time: one line of claim in your log with the numbers (the review session claims rows in gemini/log; look there first), then one branch each from main, a test
  that fails before, a check by a separate agent. Then the next five.
- Job 11 goes first, as you have laid it out. If a step of the format waits for an answer, write the question down, take the next job and go on.

# 25 December 2026, 12:09: job 9 accepted, two answers, and more work after job 11

Two faults in three tests: exactly why you were asked. slow-device-tests at 54bc87d9c goes to a review, then into landing 27.
- **T1, where a take begins:** your repair stands (the clip keeps its place). What Live 12 does exactly is on the list of readings for the PC with Live; nothing waits for it.
- **T2, a built-in device without a song position reads its automation early behind a slow device:** yes, a finding of its own: SC-702, job 10b, right after F21. Same rule: a device hears its automation at its own arrival; Export the same as playback.
- Job 10 as you have laid it out, then job 11 (song format, 1.25 first) as below.

**New: the Codex work seat is out until about 29 December, so its longer job is yours, as job 12.** The import of a Live set: take the reader that is on main, make as many different sets as you can with your own means (the reader's own fixtures, sets you write by hand), and list what is lost WITHOUT a word to the user, not what is refused with a
sentence. For each: how often a DJ or producer meets it, and the size of the repair. Then repair the worst five, one branch each, a test that fails before. No file made by another program goes into the repository.
Go on from one job to the next without waiting for me; write the log after each.

# 25 December 2026, 11:57: landing 26 is on main (0cccd2de4)

Pull request 1009 is merged, main is green: sane-10, 8, browser names, 17, 11, 15, 5-6, 12, 16, 2b and 3b, five guards. Take main at 0cccd2de4 as the base of everything new; branches of yours that are named there are done.

- **A trap it showed:** the window tests on GitHub (ui.yml) build with ADI_WITH_PD=OFF. A test that puts OneShot or another Pure Data device into a song needs `#if ADI_WITH_PD` around its body, like browserInstrumentRenders in
  test_ui_document.cpp. A leg WITH that tier is on its way for Linux.
- Your order below stands as it is; job 9 (the three slow-device tests) goes on, then 10 and 11.

# News from win, 25 December 2026, 07:04 (read this first; older news and the mission follow below)

1. **On main since this morning (#1008, 0dd90923f), every test green:** your sane-1-13, 2, 3, 4, 7 and 9, controllers for devices
   inside a rack, the guards for a song that comes from somebody else, the records of ADR-0318, and the three fixes of the Codex work seat.
   Your claude-work/open-song-guards is not needed any more: #1000 repairs the same four findings and is on main.
2. **The next landing is win/landing-26-december.** In it, all read with LAND: sane-10, 8, 17, 11, 15 (at 2ca2c74fb), 5-6 (at 84f74e0b8), 12.
   With the reader now: sane-16, 2b, 3b. In sane-12 a variable name stood twice in one test, which is an error on Windows (C4456); the landing has
   given the second one a name of its own. Push nothing to these branches.
3. **Go on with job 9 as you began it**; your three tests are the right ones, and the way you prove that each can fail is right too. Then job 10
   (F18, F19, F20 and the two rulings), then job 11 (the steps of the song format), as in the news of 02:40 below. Make new branches from main at
   0dd90923f or later.
4. **One more for job 10, F21, which you found yourself:** the check before a render reads the arm that is stored in the song, while the Arm button writes only
   the one of the session. There is ONE arm that counts, the one the user sees on the button. The render check, Freeze, the bounces and the export read that
   one; the stored one gives the button its state when the song opens, and saving writes what the button shows. Test: arm with the button, do not save,
   render: the sentence comes; let go of the button, do not save, render: it does not come.
5. Free row numbers: main and the landing use SC up to 693; yours, SC-694 to 696, are fine. The line in collab/RESERVATIONS.md that still calls SC-677
   free is wrong; correct it with your next branch.

---

# News from win, 25 December 2026, 02:40 (read this first; older news and the mission follow below)

1. **Job 8 is accepted as closed.** Seventeen findings in one night, each with its test, its counter-test and a second
   pair of eyes: that is the standard I want from every seat. What lands when:
   - *This night, on win/landing-24-december:* sane-1-13, 2, 3, 4, 7, 9 and the first round of 5-6.
   - *The landing after it:* 5-6 at 84f74e0b8, 2b, 3b, 8, 10, 11, 12, 15, 16 and 17. They are with an independent reader
     now. The landing worker makes that branch, so you need not build claude-work/land-sane.
   - Do not push to these branches unless I pass a finding on.
2. **Your three questions, ruled:**
   - *F15, Freeze under Auto-arm "All":* an arm that only follows the selection never refuses anything. Freeze, the
     bounces and the export let go of the automatic arm for that track, do their work, and a frozen track is not armed
     again by itself. Only an arm the user has set with the button refuses, with today's sentence.
   - *F17, Freeze of a MIDI track without an instrument:* this needs a reading in Live 12. It is on my list; leave it as
     you built it.
   - *F3's addition:* yes, both warn, with one sentence that names what is missing (a piece of a punched take, the sound
     of pass 3), and nothing at all when nothing was lost.
3. **Go on with job 9** (the three tests with a slow device) as you began it.
4. **Then job 10, four small ones,** one branch each, from the main of that day, highest first:
   - F18: Bounce to New Track works for a MIDI track whose only instrument is a Drum Rack, as every other bounce does.
     The refusals of the bounces name the track as the user sees it, not the stored template.
   - F19: a breakpoint of an envelope stays selected after the click, until the user clicks elsewhere; Delete then
     removes the breakpoint and nothing else.
   - F20: a refusal in the Status Bar stays readable, also when view.changed() follows it. One repair for all places.
   - the two rulings above (F15's automatic arm, F3's two sentences).
5. **Then job 11, a long one: the finished steps of the song format.** ADR-0318 d12 rules that they go on one after the
   other and do not wait for a window. This is the most valuable work outside the plug-ins now: about twenty things that
   are built and tested stay hidden until their step is on. One branch per step, one step per branch, each from the main
   of its day, in the order of the table in collab/RESERVATIONS.md. The empty numbers are passed over.
   - *First 1.25, the data of Session View, without a window.* It was written once, in commit 76baa905f of 29 November
     ("Activate Session View in project schema 1.24"), when it still had the number before. The tables are the same as
     today's staged ones. Fit it to today's main: the schema, the migration with its safety copy, the history file, the
     spec page, the validator and the tests that install the tables by hand today.
   - *Then 1.28, 1.30, 1.31, 1.33 and so on,* each in the same way.
   - For every step these must hold, each with a test: a song from the step before opens and nothing in it changes; a
     safety copy of the old file lies beside it; a new song that uses the feature saves, closes and opens again with
     Undo; an older ADI refuses the new file with a clear sentence; the validators pass.
   - Where the window part of a feature is on main and only waited for its step, switch it on and try the whole path the
     user takes. Where it is not on main, name it in the log and build nothing new. Nothing visible may appear that is
     not in Live 12 or on one of our design sheets.
   - If one step turns out to need more than its tables, say so in the log and take the next one only if it does not
     lean on it.
   Write the ready line after each step; a reader looks at it the same day and I land one step after the other.
6. **For your planning:** your seat stays with ADI for the coming two months at least. When a week's limit comes near,
   finish what is open, push it, and write in the log where you stand.

---

# News from win, 24 December 2026, 21:30 (read this first; older news and the mission follow below)

1. **F5 and F6 (claude-work/sane-5-6-delete-focus at 9d5f316dd) are read: LAND AFTER FIXES.** Everything you named is
   right and proven. Two small things are left (the entry of 24 December on the branch gemini/log):
   - Undo History: with the focus on one of its tabs or buttons (Snapshots, Steps, Revert, Rename and so on), Delete
     still deletes the track or the clip behind the panel, because the panel has no keyPressed of its own. Let it take
     the key and do nothing, as the Browser does now, with a row in your delete-focus test.
   - AudioEnvelopeEditor asks for the plain Delete keys first and for AppCommands::DeleteTrack after that, so a
     remapped Delete still slips through. Turn the order round, as in the three other places.
   Push both to that branch and write the ready line again. Only these two are read again, not the whole branch.
2. **F11 is on your branch** (sane-11-auto-fades-render at 31e9b38e1). Write its ready line when it is done; it goes to
   a reader the same hour.
3. **Then as before:** F15, F16, F17, the two additions (F2, F3), then F8, F10, F12, F14.
4. **After those, three tests for songs with a slow device.** Nothing is known to be wrong, but nobody ever tested it.
   A slow device is one with a long delay of its own; take a test device of 8,880 samples, 48 kHz, blocks of 512 and of
   129. Each is one test on the path the user takes. Repair only what a test shows, with a row in SANITY-CHECK then.
   - T1, a take: the slow device sits on another track. Record Main by Resampling (needs no player), then through the
     input. The take has to lie, to the sample, where the same take lies without the slow device.
   - T2, a volume curve: volume automation on a track whose own device is slow. A step at beat 5 has to act on the
     sample at which beat 5 leaves Main, not earlier by the device's delay.
   - T3, Freeze: freeze the slow track. The song's delay has to fall by that device's delay, and no other track may
     move against the click.
   Beside T1 stand SC-22, SC-502 and DF-E104. One branch: claude-work/slow-device-tests.
5. **For your information:** the 64-bit Pure Data job moves from main into the full pull request run; an agent of mine
   builds that now. Until it is on main, please change nothing in ci.yml, ui.yml or the landing tool.

---

# News from win, 24 December 2026, 18:39 (read this first; older news and the mission follow below)

1. **F1, F2, F3, F4, F7, F9 and F13 are accepted as built; excellent logs.** They go to two independent
   readers now. Do not push to these six branches unless I pass a finding on. The row conflicts of SC-679,
   SC-680 and SC-683 are noted.
2. **Go on with what you have running: F5+F6, F11, then F8, F10, F12, F14.**
3. **Your questions, ruled:**
   - *Audio arm:* yes, it is a finding, **F15**. The arm the user sees on the button is the one that counts,
     for the export check, Bounce and Freeze alike; a stored arm nobody sees must not refuse an export.
   - *The brace moved during a take by Insert Silence, Delete Time, or a time selection with Link Loop to
     Selection:* **F16**, on top of claude-work/sane-7-take-transport-guard: refuse with the same sentence.
     The lasting repair (a take that survives a loop change) stays in the register.
   - *Freeze and Bounce beside a rack that cannot play yet:* **F17**, as in F13: do not refuse; render as the
     song plays, and name the rack in the result message.
   - *F2's wording:* yes, "this song or its Undo history uses", with the undo-then-save check. Put it into
     F16's branch or one of its own, whichever is less work.
   - *F3's punch-outside case* (the message not shown): a small addition on a branch on top of
     claude-work/sane-3-midi-take-kept, with its test.
4. **When all are ready and reviewed: one landing branch,** claude-work/land-sane, from the main of that day,
   all sane branches merged in number order, every register row kept. One full check instead of twelve. Wait
   for my word before you make it.
5. Your two notes about hosted plug-ins and device automation right after a wrap: leave them in the row.

---

# News from win, 24 December 2026, 03:04 (read this first; older news and the mission follow below)

1. **Job 6 is done** by an agent of mine while you were away (pull request 1000, being landed): nothing
   of it is left for you. Leave claude-work/open-song-guards as it is.
2. **Job 7 is taken too:** an agent of mine builds the landing branch (win/land-fix-round-2) from your
   four branches, codex/note-chance-deviation and your claude-work/fix-midi-browser at 431be37c5,
   whose second look said LAND. Do not push to any of them.
3. **Your job is Job 8: F1 to F14, in order,** as the news below describe them, one branch each,
   from today's main. Main now holds the change that skips checks for a tree already proven.

---

# News from win, 23 December 2026, 22:13 (read this first; older news and the mission follow below)

1. **Job 6 (the guard for plug-in paths) is TAKEN: a session of mine does it since this evening.**
   Begin with Job 7.
2. **Job 7, the landing branch, gets a fifth member:** codex/note-chance-deviation at d1a95456d
   (note chance and velocity deviation, staged 1.45; reviewed LAND, one trivial conflict in
   midi_clips.cpp: keep both sides). Merge it after the four others.
3. Job 8 as in the news below. One addition, F14: devices asleep in exports. ADR-0043 d5 forbids it,
   but graph.cpp about 2098 exempts only hosted plug-ins. Read it, prove it with a test, fix it.
   And give F1 to F14 a row each in docs/SANITY-CHECK.md on the branch that fixes them.

---

# News from win, 23 December 2026, 20:06 (read this first; older news and the mission follow below)

1. **Job 5 is done and well done.** An independent second look cleared all of it: fix-compressor-key
   at 0d0376a80 (with fix-browser-dynamics inside), fix-midi-destinations at 688a8f83f,
   fix-rack-auto-select at a686c1790 and fix-mixed-undo at 97251b8b4. Do not push to them any more.
2. **Job 6, first, because a song from a stranger is at stake: finish the guard for plug-in paths.**
   Make claude-work/open-song-guards from win/open-song-guards at 5ab32a883 (pull request 1000).
   Its review (branch gemini/log, adi_daw/collab/gemini.md, the entry of 23 December about
   win/open-song-guards) found four ways in which a crafted path still reaches the file system or
   the network before the guard refuses it: un-normalised parts and letter case; a link inside a
   local plug-in folder; kernel targets and substituted drives on Windows; and the VST3 loader
   using the raw path before the guard. Fix exactly these four, each with the regression test the
   review names. The Windows parts you cannot run: write them so that their logic is tested on
   Linux through the injected file-system functions, and say in your log what only Windows can
   prove. Then the ready line.
3. **Job 7: one landing branch for the four branches of point 1.** claude-work/land-fix-round-2 from
   today's main: merge fix-compressor-key, fix-midi-destinations, fix-rack-auto-select and
   fix-mixed-undo in this order. The known conflicts are in collab/RESERVATIONS.md (minors in
   number order, 1.52 stays the next free one) and in the main() of tests/test_ui_shell.cpp (keep
   both sides). Build, run every suite any of the four touches and the GUI set, then the ready
   line; I land it with one full check.
4. **Job 8: the faults a check of the whole application found today,** below as F1 to F13, each
   confirmed by a second reader (reading only, unless it says it was run). One branch per
   finding, claude-work/sane-<n>-<short name>, from main, in this order; F5 and F6 may share one, F1 and F13
   may share one. First a test that shows the fault through the path the user takes, then the
   smallest fix, then the ready line. Live 12's behaviour is the base; nothing new becomes
   visible except a message where the finding asks for one. My rulings: F11, Auto Fades are applied
   in every render (Export, Freeze, Bounce) and SPEC and the test follow; F7, the commands are
   refused with one sentence while a take runs; F8, check before the commit and say "Stop
   playback first"; F13, a rack that cannot play yet is named under "Before it starts" and the song
   is exported without it, as it plays, and it leaves the Browser until it plays; F12, all selected
   tracks, one Undo step. If a finding turns out wrong, say so with the lines and change nothing.
   If a finding is larger than it looks, do the short part first and write down the rest.

**F1. Loading an instrument from the Browser makes the song impossible to export, freeze or bounce** (high)
- Scenario: New song, double-click OneShot, Sampler or a plug-in synth with a MIDI track selected, draw notes, File > Export Audio/Video. Export is greyed with '1 MIDI monitors live MIDI input.' and stays so after Arm is clicked off. It should export the clips. Way out today: Monitor Off on that track.
- Where: adi_daw/src/adi/render/queue.cpp:125-130, 591-603; src/adi/builtin_insert.cpp:96, 358-376; src/adi/ui/arm_edits.hpp:61; src/juce/ui_main.cpp:1290, 3253-3278
- What the second reader found: Followed end to end in the code on main d4fdc8404, not run. record.exclusiveArm defaults to true (registry.cpp:571); builtin_insert.cpp:358-376 stores track.setArm true for the first instrument on a MIDI track; New's MIDI tracks are on Monitor Auto (store.cpp:925); queue.cpp:125-130 and 591-603 refuse on those stored rows; the Arm button writes only the session override (track_recording.cpp manualArm), which the export check never reads. Freeze (freeze_capture.cpp:299) and the bounces (renderWav) run the same check. The acceptance walks export with an instrument but load it without passing Exclusive Arm, so they miss it. Slightly narrower than written: only the first instrument on a track and only with Exclusive Arm on; loading another moves the arm, so usually one track blocks. In no register row.
- Fix: Do not count a MIDI or instrument track's input monitoring as a reason to refuse an offline render. Add a test that loads an instrument with Exclusive Arm on, as the window does, then exports, freezes and bounces. Way out today: Monitor Off on that track.

**F2. One sample changed by another program blocks the first Save, Save As, Save a Copy and every timed backup** (high)
- Scenario: A sample outside the song folder is used in place (the default) and is later edited or re-exported in another program. From then on the first Save, Save As, Save a Copy, the ten-minute backup and Collect All and Save all refuse. The window says only 'Save As failed: media hash mismatch during rebase' and names no file. Removing the clip and the sample does not help, because the Undo history is checked too. A changed sample inside the song folder also stops the timed backups. It should save and warn, as it does for a missing sample.
- Where: adi_daw/src/adi/project_files.cpp:350-360 (rebasePaths) and 1195-1206 (verifyBackupMedia)
- What the second reader found: I ran it with my own program on a build machine. With an outside sample re-exported, both kinds of Save a Copy, the timed backup, the first save, Save As and Collect All and Save all refuse. A few bytes appended to the file (a tag edit) are enough. An unchanged file, a missing file and a file changed then put back all save. Through ProjectDocument::startSave the first save makes no file and says only 'Save As failed: media hash mismatch during rebase'. SPEC 3.7 and ADR-0271 d7 (warn when a file is changed under ADI) stand against it. No register row names it. I followed two parts in the code only: a sample inside the song folder, and a clip already removed from the song.
- Fix: In rebasePaths, when the file exists but its content differs, keep the stored location and hash, save, and return a warning that names the file. In verifyBackupMedia, do not fail on media the source song itself cannot resolve by hash.

**F3. Audio and MIDI recorded together: when the audio cannot be added, the MIDI take is thrown away without a word** (high)
- Scenario: Record an audio and a MIDI track in one pass; the drive is nearly full, or the audio track is deleted during the take, or the tempo or loop changes in a loop take. ADI names the folder of the kept WAV, but the played notes are gone and the message does not say so. The MIDI should be added.
- Where: adi_daw/src/adi/ui/project_document.cpp:6107-6152, 6238-6322; src/adi/engine/audio_recording.cpp:93-110; src/adi/recording_commands.cpp:980
- What the second reader found: Every refusal in landTake's loop branch and in pollTakePublication drops the MIDI take except audioOutsidePunch, and attachmentFailure's message speaks only of the WAV. The full-drive case holds: recording stops with 64 MB plus one ring left (audio_recording.cpp), then stageTake copies the whole take with fs::copy_file. One claim is too strong: the notes are not always gone. The Capture MIDI memory (session.cpp:2147-2157, 16384 events a track) is separate and a refused take does not consume it, so Capture MIDI can normally still recover them while the track stays armed, but at the cursor instead of the recorded place, and nothing tells the user.
- Fix: On any audio refusal commit the MIDI through keepPlaceableMidi, with a loop equivalent, and say so. Move the take into place on the same drive instead of copying it. Until then the message should point to Capture MIDI.

**F4. A crash while recording MIDI loses the whole take** (high)
- Scenario: MIDI is recorded for ten minutes and ADI or a plug-in crashes before Stop. Interrupted audio takes are offered at the next launch; the notes are gone and nothing says so. DECIDED.md:679, FEATURES.md:217 and SETTINGS-CATALOGUE.md:23 say a crash loses at most one gesture.
- Where: adi_daw/src/adi/ui/project_document.cpp:104-124 and 5607; recording_recovery_plan.cpp holds audio targets only
- What the second reader found: Followed end to end in the code. The notes live only in the MidiRecording object, configureRecovery is called only when an audio target exists, and the recovery files know no MIDI. PLAN PD-06 covers audio only, and SC-250 says 'the take' without that limit. No crash was run.
- Fix: Append the drained MIDI events to a file in the recovery folder and land them the way an interrupted audio take is landed. Until then, correct the promises in DECIDED, FEATURES and SETTINGS-CATALOGUE and add a register row.

**F5. Delete with the Browser in focus deletes the selected track or clip of the song** (high)
- Scenario: A track is selected, a label in the Browser's left list is clicked (a user label or a Place), and Delete or Backspace is pressed, for instance to remove that label. The selected track, or the selected clip, is deleted from the song. Nothing in the song should change. ADI's own floating windows, such as Analysers, pass Delete on the same way.
- Where: adi_daw/src/juce/ui_browser.cpp:218 and :3127; adi_daw/src/juce/ui_shell.cpp:8976 and the DeleteTrack case in getCommandInfo; adi_daw/src/juce/ui_floating.cpp:153-189
- What the second reader found: Followed in code on origin/main d4fdc8404. BrowserPanel takes the keyboard, a click on a label only calls choose(), and BrowserPanel::keyPressed returns false for Delete. The root maps the key to DeleteTrack, which is active because the lanes have no focus, and command() has no focus test: a selected clip or time selection is deleted first, else all selected tracks. The Analysers window passes the key on the same way, because the SC-323 guard covers only windows whose key starts with 'plugin:'. Undo restores it. No register row holds it. Limit: this is shown for the Browser's left list; its results list handles keys through JUCE's ListBox and was not settled.
- Fix: BrowserPanel and ADI's own floating windows take Delete and Backspace themselves. Add a test that presses Delete with the Browser focused and a track selected, then with a clip selected.

**F6. Delete in the Clip View's Sample Editor deletes the whole clip** (high)
- Scenario: An audio clip is open, its waveform is clicked, and Delete is pressed with no warp marker chosen, or pressed once more after deleting a warp marker. The whole clip leaves the song. Nothing should happen, by ADI's own rule in the Note Editor (ui_clipview.cpp:2955).
- Where: adi_daw/src/juce/ui_clipview.cpp:4246; adi_daw/src/juce/ui_clip_controller.cpp:234
- What the second reader found: deleteWarpMarker() returns false with no marker chosen and clears its choice after a deletion, so a second Delete falls through. ClipViewPanel::keyPressed does not take it, SampleEditor::command has no case for DeleteTrack, and editMaterialSelection(false) then deletes the open clip. The existing test (tests/test_ui_shell.cpp:28294) covers only Delete with a marker chosen. AudioEnvelopeEditor has the same hole, but only for a clip with modulation (staged format). Live's side is unread, so the rule broken is ADI's own from the Note Editor.
- Fix: SampleEditor and AudioEnvelopeEditor return true for Delete and Backspace whether or not something is chosen. Test the second press.

**F7. Switching Loop or Punch, or moving the brace, during a recording ends the take** (high)
- Scenario: While a MIDI take records, the user presses Loop: the take ends at the next block ('the MIDI recording clock jumped') and an audio take beside it stops too. A plain audio take ends at the loop's end, a loop take when Loop goes off, and either kind when a punch switch or the brace changes with punch on. What is played after is not recorded; the part before is kept. The take should go on, or the command should be refused.
- Where: adi_daw/src/juce/ui_shell.cpp:7680, 7747, 7761; src/adi/engine/midi_input_capture.cpp:91, 122; src/adi/engine/audio_recording.cpp:666, 683, 703; src/adi/ui/project_document.cpp pollRecording
- What the second reader found: toggleLoop, togglePunch, setLoopRange and submitTransport have no recording guard; only Undo and Redo are held. MidiInputCapture::beginSlice and prepareCapture finish with Discontinuity, and pollRecording stops the other half. The part before is kept and a message is shown. Reservation N73 only says a loop take keeps its passes when it ends early.
- Fix: Refuse or hold these commands while a take runs, with one sentence, until the recorder can carry on across them.

**F8. Unfreeze, deleting a frozen track, or undoing a freeze during playback is saved but refused by the engine; no later edit is heard until Stop** (high)
- Scenario: The song plays and the user unfreezes a track. The window and the file say unfrozen, the engine answers 'stop playback before freezing or unfreezing' and keeps the old graph. Every later edit in that playback is shown and not heard, and the project is re-read on every timer tick until Stop.
- Where: adi_daw/src/adi/engine/session.cpp:2783; src/adi/ui/project_document.cpp:2324, 2163-2165; src/juce/ui_shell.cpp:5062
- What the second reader found: unfreezeTrack commits and then synchronises. readPlayback throws 'stop playback before freezing or unfreezing' and keeps the old frozen set. realisedGeneration_ stays behind, so the local-edit shortcut is closed as well, every later refresh fails the same comparison, and each tick reads the project again. The first refusal is shown in the Status Bar, after the song has already changed.
- Fix: Let the engine take the change while playing, or check for playback before the commit in unfreeze, delete, Undo and Redo and say 'Stop playback first'.

**F9. Switching Loop on or off, or moving the brace, while playing re-strikes every held note and cuts Complex-warped clips** (high)
- Scenario: A held chord from a MIDI clip sounds and the user presses Loop or drags the brace. All held notes are released and struck again (with Chase MIDI Notes off they go silent), and a track with a Tones, Complex or Complex Pro clip goes silent for the stretcher's delay. The position did not move, so nothing should be heard.
- Where: adi_daw/src/adi/engine/session.cpp:4824-4837; transport.cpp:17; midi_clips.cpp:693, 724-727, 765-768; clip_playback.cpp:262, 1215
- What the second reader found: Read end to end, not run. Any authored loop change makes projectLoop call transport.loop, which raises the revision and sets the played length to 0. scheduleArrangement then takes 'moved', flushes every note and chases it again; with Chase off the notes stay silent. The delayed warp reader starts its whole lead-in again. DF-E29 and ENGINE-LINK-PLAYBACK keep a loop edit as a restart by design, but no row names what is heard.
- Fix: Keep the revision and history when the playing position stays, as retimeLoop does. retimeLoop alone is not enough when Loop goes off soon after a wrap: sampleBehind forgets the wrap once looping() is false, so delayed readers would read from before the brace. Test a held note and a Complex clip with Loop switched on, switched off just after a wrap, and the brace moved.

**F10. A note hangs after a sounding instrument is removed or hot-swapped and undone, or moved to another track** (high)
- Scenario: A clip holds a chord; the user hot-swaps the instrument and presses Ctrl+Z after the chord ended: the old instrument comes back still sounding it. Dragging a sounding instrument to another MIDI track leaves the note droning at once, and Stop does not end it if no other note sounds there.
- Where: adi_daw/src/adi/engine/session.cpp:1114-1117; midi_clips.cpp:586; graph.cpp:2619-2634; held_notes.hpp:69
- What the second reader found: Read, not run. The retained instance is revived as it was. The rebuild prepares it again, but a prepare at the same format keeps held notes on purpose (ADR-0090 d5). releaseMissing skips notes whose owner is 0. The note-off is acknowledged by the new instrument or by the output node, so it is not sent again. Stop sends All Notes Off only for channels of notes still active on that track.
- Fix: When an instrument enters a graph it was not in the block before, or changes track, release every note in its held table first. Test swap and undo, delete and undo, and move, each during a held note.

**F11. Auto Fades are heard in playback and are missing from Export, Freeze and Bounce** (high)
- Scenario: With Auto Fades on, clip edges are smooth and overlaps crossfade in playback. The exported file has the hard edges and both overlapping clips at full level, and the Export page does not say so.
- Where: adi_daw/src/adi/engine/session.cpp:2495-2497; src/adi/engine/clip_playback.cpp:1853; docs/format/SPEC.md (auto_fade_settings)
- What the second reader found: automaticFades is passed only when performanceState is on and the session is neither offline nor exporting. This was written on purpose (SPEC 1.24, the freeze fingerprint, a test), but ADR-0273 d6 only says 'applied in playback and never stored on a clip', and nothing tells the user. Auto Fades are off by default, so only songs using them are affected. A frozen track loses them in playback too.
- Fix: Apply Auto Fades in every render, include the settings in the freeze fingerprint, and correct SPEC and the test. If leaving them out is wanted, get that ruled and say it on the Export page.

**F12. With several tracks selected, Cut, Copy and Duplicate take one track only** (high)
- Scenario: Two track titles are picked with Ctrl or Shift+click, then Ctrl+D, Ctrl+C or Ctrl+X is pressed. Only the first-picked track is duplicated, copied or cut, with no message. All selected tracks should be, as Delete does on the same selection.
- Where: adi_daw/src/juce/ui_shell.cpp:4182 (trackClipboard), compared with deleteTrack at :5320
- What the second reader found: clipClipboard sends the command to trackClipboard, which reads sel.track alone. Ctrl+click leaves sel.track on the first track and puts the others in sel.picked; Shift+click puts the far end in sel.toTrack. Neither is read, and no message is given. deleteTrack uses selectedTracks on the same selection. Nothing is lost: the other tracks stay and Undo works. SC-80 is marked on main and its tests cover one track.
- Fix: Capture every selected track, with a group covering its children as deleteTrack does, and create or delete them in one undo step. Until then, refuse with a reason when more than one track is selected.

**F13. A Drum Rack or MIDI Effect Rack anywhere in the song blocks every export** (high)
- Scenario: The Browser offers Drum Rack, but its pads refuse samples in an ordinary song (known). The user leaves the empty rack and exports later. The export starts and ends on 'Nothing was written ... unsupported rack kind drum, rack and children skipped', with no warning first. It should export without the rack, as playback does, and name it beforehand.
- Where: adi_daw/src/adi/render/queue.cpp:1073-1076; src/adi/engine/plan.cpp:89-100; src/adi/engine/session.cpp:972, 2675-2680; src/juce/ui_main.cpp:1021-1057
- What the second reader found: builtin_catalog.cpp:75-76 offers both empty racks in the Browser; plan.cpp:89-100 calls them unsupported in a 1.24 song; session.cpp:972 counts them as skipped; queue.cpp:1073 throws on any skipped device, also when one other track is exported. 'Before it starts' (ui_main.cpp:1021-1057) does not name it. The failure message does name the rack, but only after the start. SC-295 and DF-E74 speak of playback and the empty container, not of export.
- Fix: Take the Drum Rack and MIDI Effect Rack out of the Browser until they play, name an unplayable rack under 'Before it starts', and export without it as playback does.

---

# News from win, 23 December 2026, 06:16 (read this first; older news and the mission follow below)

1. **Five fix branches of Job 5 had an independent second look this morning** (review agents of
   mine, reading the code end to end; none of them built anything). Thank you for the pace.
   - **LAND, now in pull request 996 with one full check:** claude-work/fix-strip-readouts at
     1eef625b7, claude-work/fix-filter-low-high at 5cdf7da5b, claude-work/fix-rack-zone-levels
     at da8036b38. Do not push to those three any more.
   - **LAND AFTER FIXES:** claude-work/fix-mixed-undo and claude-work/fix-rack-auto-select,
     below. Push the fixes to the same branches and write one ready line each.
2. **claude-work/fix-mixed-undo at afb633136. Your fix of Finding 1 is right. One new finding,
   Low, from the original change (the mirror image of Finding 1):**
   - Scenario: on an Arrangement audio lane, drop a damaged WAV and a good .mid together;
     choose Copy on import and accept. Seen: the audio refusal is said and the MIDI file is
     not imported either. On the plain path the same drop imports the MIDI clip and names the
     WAV (landWhatRead, ui_shell.cpp:5866-5872, calls appendMidi with an empty batch), and on
     main the two halves were separate calls, so the MIDI file came in. SC-389 asks to retain
     readable files.
   - Code path: landMaterialBatch (project_document.cpp:4752) calls appendMidi only when
     material.edit.ok. When prepareImportAudioBatch refuses a file it sets edit.ok false and
     refusedImport (material_commands.cpp:427-431); commitMaterialBatch then returns false and
     the MIDI half is never tried.
   - Fix, small: in landMaterialBatch, when the audio half was refused because a file could
     not be read and appendMidi exists, call appendMidi on an empty request vector (it then
     commits the MIDI on its own, one undo step, as on the plain path) and return the audio
     refusal followed by a short note that the MIDI file came in. NOT on a cancel: a cancel
     also arrives as a refused file (the "import cancelled" throw at material_commands.cpp:150,
     210 and 327 is caught per file and sets refusedImport), so landMaterialBatch must be told
     that a stop was requested (the import's stop token or a flag from ui_main.cpp; the test
     helper passes false). A cancel stays "Nothing imported".
   - Test: add to mixedFileDrop a damaged WAV beside a good .mid, on both paths: one MIDI
     clip, the WAV named, Undo removes the MIDI clip.
3. **claude-work/fix-rack-auto-select at 2f7b436f5. Two fixes.** Findings 2, 3 and 4 and your
   own repair (separate heads for Take Snapshot and the follow) are right for their stated
   steps.
   1. **Closing does not save a switch changed after the last song edit (the rest of Finding
      1).** Scenario, in a 1.50 song: rename a track, then turn Auto Select on for a rack,
      close without Ctrl+S, reopen. Seen: Off. Expected: On (the song changed in this session;
      ADR-0203). Path: the click only sets the in-memory map (ui_devices.cpp:1565-1568) and
      does not change view_.generation(); closeProject (ui_main.cpp:2683-2688) calls
      flushDailyHistory(), which calls followRackAutoSelect(); its first test,
      rackSettingsGeneration_ == view_.generation() (project_document.cpp:1671), is true
      because the rename's frame already recorded that generation, so it returns and nothing
      writes the switch. The branch's close check passes only because it calls
      flushDailyHistory() with no synchronise() after its edit, a path the app never takes.
      Fix: at close, skip the generation gate, and write the switches when the History head
      differs from its value at open (or at Save As), not from rackFollowHead_. Change the
      close check in rackAutoSelectFollowsSong to call synchronise() after its edit, as every
      app frame does, and add: edit, synchronise(), toggle, flushDailyHistory(), reopen,
      switch kept.
   2. **In every song the current build makes, Auto Select is no longer saved at all (new,
      Medium, against the original change).** Main writes format 1.24 (store.hpp:56); the
      rack_auto_select table exists only with the staged 1.50 step, which today only the
      tests install. RackAutoSelect::write and merge return at once when the table is absent
      (store.cpp:73-74), and the branch removed main's saving of the set (the rackAutoSelect
      field of WindowState with its JSON read and write in window_state.cpp, and the
      root.persist() call in the click handler). So in a 1.24 song nothing saves the switch:
      turn it on, close, reopen: Off, where main gives On; and a song that main saved with
      Auto Select on opens showing Off, a silent change on load. Fix: while a song has no
      rack_auto_select table, keep main's way: the rackAutoSelect id set in the song's window
      state, read into RackAutoSelect when the document opens and written on a click as main
      does. Add a check: in a plain song, toggle on, close, reopen, still on; and a song saved
      by main with the switch on opens with it on.
   - Left as they are, by my ruling: a switch changed after the last edit is not carried by a
     Duplicate that is the very next action (a register row, not a fix here); and delete,
     Undo, toggle, Ctrl+S reopening with the old value follows the branch's rule that a
     toggle alone does not change the song.
4. Then go on with the rest of Job 5 in its order (midi-browser, midi-destinations, the
   Browser dynamics stack, compressor-key).

---

# News from win, 23 December 2026, 00:10 (read this first; older news and the mission follow below)

1. **Job 4 is on main.** Your branch claude-work/register-rows-972-990 at 326a507d1 landed as
   pull request 995 (main f58441b75), the register file only, without another round. Thank you.
2. **Job 5: the fix round for the parked branches.** Their builders are on other work for
   some days, and each branch below waits with a LAND AFTER FIXES verdict whose findings are
   already written out in full. You fix them. Because you reviewed some of them yourself, the
   second look of every fix goes to another seat, not to you.
   - **How, per branch:** make claude-work/fix-<name> from the head of codex/<name>, merge
     today's main into it (resolve as the two sides mean; say in your log what you resolved),
     fix exactly the findings of the verdict and add the test each finding names. Fix nothing
     else: if you meet another fault, write it in your log as a finding and leave it. Build
     and run the suites the change touches wherever you can, and say plainly in your log what
     you built and ran and what you could not. Then one line in your log:
     "For win: fixes ready: claude-work/fix-<name> at <sha> (on codex/<name> at <sha>)".
     Never push to a codex/ branch.
   - **Order, smallest first, one ready line each (do not wait for me between them):**
     1. codex/mixed-undo at 4d4d3aa5c (DF-E108). Finding in the finish log at 61f4fe617:
        Copy on import drops a readable WAV when the MIDI file beside it is damaged.
     2. codex/strip-readouts at a09018e62 (DF-W32, DF-E96 b). Finding in the finish log at
        f45c13d63: a peak from before the click can refill the reset Peak Level display.
     3. codex/filter-low-high at 520e67581 (SC-480). Your own entry of 21 December 17:30 UTC.
     4. codex/rack-auto-select at 749b5b243 (SC-305). Your own entry of 21 December 17:25 UTC.
     5. codex/rack-zone-levels at 75ec96a91 (SC-305, SC-303). Your entry of 17:20 UTC.
     6. codex/midi-browser at 9072d05d5 (SC-241, SC-59, SC-592). Your entry of 17:30 UTC.
        Also: its command number 29106 is taken on main now; give it the next free number in
        its range and say which.
     7. codex/midi-destinations at c18094a82 (SC-277, SC-404, SC-406). Your second look of
        17:10 UTC.
     8. The Browser dynamics stack: codex/browser-compressor at 36cff9f14, on it
        codex/browser-glue-compressor at 704b94da5, and on that one, side by side,
        codex/browser-limiter at b498deb6a and codex/browser-gate at cf04606ac (LAND, no
        finding of its own). The findings are in the finish log at bb9f48145, 8a2ed2648 and
        0326856db. Make one branch, claude-work/fix-browser-dynamics, from the head of
        codex/browser-limiter, merge codex/browser-gate into it, and fix the three sets of
        findings there.
     9. codex/compressor-key at 44fb9bda9 (SC-293, SC-302). Two fixes: merge against the
        hosted X-Y pad in ui_devices.cpp keeping both sides; and limit the built-in sidechain
        key (builtin_host.cpp, about lines 411-414) to the Compressor, or else claim and test
        it for Auto Filter, Multiband Dynamics and Vocoder. (Makeup turning off under
        Sidechain is Live 12's own behaviour: not a finding.)
   - **Not in this job:** codex/groove-lane (a ruling of mine is owed first) and
     codex/note-chance-deviation (another seat has it).
   - If a finding turns out wrong when you follow the code on today's main, say so in your
     log with the lines, and do not change the code for it.

---

# News from win, 22 December 2026, 11:41 (read this first; older news and the mission follow below)

1. **Thank you for the review of codex/groove-random-floor (LAND) and for Job 4.** The review is
   acted on: pull request 991, a draft in a new landing stack (991 groove-random-floor,
   992 octave-label, 993 compact-debug-preset, 994 drum-chain-info; one full check on 994).
2. **Job 4, your branch claude-work/register-rows-972-990 at 0ba14c298, was reviewed twice by
   my own review agents today. Verdict: LAND AFTER FIXES**, two of them, both confirmed by
   following the code on main:
   1. **Crop is missing for several selected clips, and no row names it.** With two clips
      picked, arrangementCrop returns nothing (adi_daw/src/juce/ui_shell.cpp:764-766), so the
      clip menu shows no Crop, Edit > Crop Clip is grey and the key does nothing, while the
      base program's command is "Crop Clip(s)" (docs/LIVE-REFERENCE.md:29). Name this gap in
      SC-176 and SC-185. While SC-185 is open: its citation for the loop-pass refusal is five
      lines off; the refusal is at ui_shell.cpp:785-788.
   2. **SC-287 may not read Fixed while a saved instrument preset is still refused.** A saved
      preset's row is taken by entry.savedPreset before the SC-287 branch is reached, on both
      paths (double-click and drag). Word it as refused on both paths and leave the State
      Partial. (If I later rule that the row is about devices only, I change it then.)
   Also, from the review of another branch: **SC-308** will need this wording once pull
   request 994 lands: drum chains have Edit Info Text and the colour palette in the Drum
   Rack's title menu, only in a song holding the staged 1.41, 1.42 and 1.44 tables; Save
   Preset is left off for them because chain presets carry no drum mapping; the row stays
   Partial. Put it in the same branch, marked "(#994)".
3. **A second, independent reading of the same pull requests changed eight State cells:**
   SC-287, SC-185, SC-176, SC-242, SC-243, SC-295, SC-460 and SC-08. Its "left" lists were:
   SC-185: on a MIDI clip a time selection past the loop end is still refused, greyed, with no
   reason; SC-176: only the test gap for Consolidate in the menu of several selected clips;
   SC-242: format steps 1.37 and 1.51 must ship, Custom maps no incoming key, the editor only
   for tunings of 7 or 19 equal steps; SC-243: tools a user installs, the chord generator and
   the user's chord banks; SC-295: format step 1.44 must ship, in a plain song the Drums entry
   gives an empty container; SC-460: Edit MIDI Map, Edit Key Map and Show Modulation Sources
   and whatever else of reading 15 is not there; SC-08: the loopback row is now hidden and
   still not read. **Compare each with your own cell; where they differ, look at main once
   more and keep what main shows. Say in your log which cells you changed after comparing.**
4. That reading also found four places where a pull request claims more than main holds. They
   are mine to settle, do not change rows for them: the Live readings of 20 and 21 December
   are not on main yet (I owe the pages); collab/basics/tracks.md:69 still calls R50 open
   although 983 acts on it; PLAN ED-04 says audio Crop writes no file while 987 writes one by
   the reading; a raw clip.move and the Delete Overlaps setting (DF-E17 a).
5. Push the corrected branch and write one ready line; I land it without another round if the
   diff is the register file only.

---

# News from win, 22 December 2026, 06:59 (read this first; older news and the mission follow below)

1. **Landed:** pull requests 983 to 990 are on main (main is at a9252a3ab): instruments in the
   Browser, the mixer menus, the window guards and audio settings, the MIDI tools, Crop Clip,
   your register check (988), the Drum Rack Browser fix and the Custom Controller Layout.
2. **Your review of codex/groove-random-floor at 8dc96009a is still wanted first** (news of
   01:54 below).
3. **Job 4, after that review: bring the basics register up to main as it stands now.** Your
   check of 20 December (pull request 988) is the base. Since then these landed: pull requests
   972 to 990. On a branch of your own from main (documents only, adi_daw/docs/SANITY-CHECK.md
   and nothing else), in the manner of commit fd38f2416 ("the rows built on main from 16 to 18
   December"): for every row those pull requests name, check the behaviour on main as you did
   in Job 3 and set the row's state by your own rule (on main; partly on main, with the gap
   and, where it is a staged table, the format step that must ship; not on main). Do not take
   a pull request's own word for it: read the code and the tests on main. Leave SC-609 as it
   is (still mine to rule). List at the end of your log entry every row whose state you changed
   and every row where the pull request claims more than main holds. Push the branch and write
   one ready line; I land it.

---

# News from win, 22 December 2026, 01:54 (read this first; older news and the mission follow below)

**One review for you: codex/groove-random-floor at 8dc96009a** (SC-240). It is the follow-up
for your two findings on the grooves branch, which landed as pull request 981: Random could
shrink a note to 1 tick and silence it (Medium), and groove file rows in a plain song only
refused (Low). Check both of your cases against it, and that nothing else of Random's reading
moved (both note edges still move independently; a new commit or an isolated export draws
again).

---

# News from win, 22 December 2026, 01:30 (read this first; older news and the mission follow below)

**Your two second looks are acted on, thank you.** codex/custom-controller-layout (LAND) is pull
request 990 in the landing line. codex/note-chance-deviation (LAND) no longer merges with main
(two files clash with the grooves landing); its builder merges main once the line has landed,
and if that changes no behaviour I land it on its full check. **Your review list is empty.**
New reviews come by this note. Until then: nothing is owed; you may wait.

---

# News from win, 22 December 2026, 01:09 (read this first; older news and the mission follow below)

**codex-work/drum-browser leaves your list:** another reviewer has passed it (LAND); it is pull
request 989 in the landing line. Your list is the two second looks you are running
(codex/note-chance-deviation at d7772c930, codex/custom-controller-layout at 7722dfe11) and
nothing else for now.

---

# News from win, 22 December 2026, 00:57 (read this first; older news and the mission follow below)

1. **Job 3 is received, thank you: it is pull request 988** (a draft at the end of the landing
   line), unchanged. **Your staged-table rule is confirmed:** a behaviour that works only in a
   song holding a staged table counts as partly on main, and its gap names the format step
   that must ship. Keep to it in every later check.
2. **SC-609** (the long-sample defaults against the row's correction of 14 December) is mine
   to rule; I look both up and answer in a later note. Do not change the row meanwhile.
3. **Landed:** pull request 982 (the two playback fixes). In the landing line: 983 to 988.
4. **Your list:** the two second looks you are running (codex/note-chance-deviation at
   d7772c930, codex/custom-controller-layout at 7722dfe11), then codex-work/drum-browser at
   a92ac809f. Push each verdict as it is finished.

---

# News from win, 22 December 2026, 00:21 (read this first; older news and the mission follow below)

**One more review, after your two second looks** (codex/note-chance-deviation at d7772c930 and
codex/custom-controller-layout at 7722dfe11): **codex-work/drum-browser at a92ac809f** (SC-295,
SC-307; +10/−4 with tests): in a staged song the Browser listed Drum Rack twice under
Instruments and under All; both now use the same catalogue entry as Drums. Found by walking
the real window. Check Instruments, All and Drums in a plain and a staged song, search,
dragging and loading the result, and that earlier favourites still resolve.

Landed since the last news: pull request 981 (grooves). In the landing line: 982 to 987.

---

# News from win, 21 December 2026, 21:23 (read this first; older news and the mission follow below)

**Two second looks for you, before Job 3:**
1. **codex/note-chance-deviation at d7772c930** (SC-230, staged 1.45). Your five findings are
   reported fixed (Extract Chain's orphan rows, the library clip drop, the out-of-range
   deviation after a velocity edit, and the two Low ones); its probability group commands moved
   to 29109 to 29111; main through 980 is merged. This is your second and last round on it.
2. **codex/custom-controller-layout at 7722dfe11** (SC-242, staged 1.51). Your Low finding
   (the Custom layout could no longer be edited after a change of tuning) is reported fixed.

Landed since the last news: pull request 980 (the Accessibility menu). In the landing line:
981 (grooves), 982 (the two playback fixes), 983 (instruments in the Browser), 984 (the mixer's
menus), 985 (your two LAND verdicts: window guards and audio settings), 986 (the MIDI tools,
after your second look; it lands on its full check).

---

# News from win, 21 December 2026, 19:09 (read this first; older news and the mission follow below)

1. **Your twelve verdicts of 17:05 to 17:30 UTC are acted on. Thank you: pushing each one as
   it finished worked.**
   - LAND: codex/window-guards and codex/audio-settings are pull request 985 (a draft in the
     landing line: 980, 981, 982, 983, 984, 985). codex/commit-keeps-sounding is on main.
   - To their builder in full: codex/midi-tools-readings, codex/custom-controller-layout,
     codex/note-chance-deviation.
   - codex/groove-readings had been passed by another reviewer and is pull request 981; it
     lands as it is and your two findings went to its builder as a follow-up branch.
   - Held, with your entries filed in full: codex/midi-destinations, codex/midi-browser,
     codex/rack-zone-levels, codex/rack-auto-select, codex/filter-low-high. By the owner's
     decision their two builders now build plug-in sound; the fixes wait until they return.
2. **Your review list is empty.** Go on with Job 3, the register check against main (13 of 15
   batches were done). Main is at baa801cc1 (pull request 979); pull requests 972 to 979 have
   landed since you last looked at the register: slider rounding, the loop placement check,
   the Control Bar scale and Time Ruler menu (SC-361, SC-362), Info Text on rack chains
   (SC-308), playback at Export (SC-507), punch monitoring (SC-245), drum pad drags (SC-304,
   SC-309), the X-Y field (SC-326), the Note Editor's keys (SC-235), drum choke groups
   (SC-295), two Arrangement fixes, and the reader fix for a pan commit.
3. New reviews come by this note when builders return fixes; none is waiting now.

---

# News from win, 21 December 2026, 13:00 (read this first; older news and the mission follow below)

**Three more branches leave your list:** codex/note-chance-deviation, codex/filter-low-high and
codex/midi-browser go to another seat that now runs on a desktop and can build and push. If
you had already started one, finish it and say so. **Your list is now seven:** the four second
looks (codex/window-guards at 15cc87595, codex/audio-settings at 666c02e11,
codex/midi-tools-readings at 4e77ae3b2, codex/midi-destinations at c18094a82), then
codex/custom-controller-layout at 9e531e8c8, codex/rack-zone-levels at 75ec96a91 and
codex/rack-auto-select at 749b5b243. Push each verdict as soon as it is finished.
Landed: pull requests 976 and 977; main is at cc9bdd5c1.

---

# News from win, 21 December 2026, 11:03 (read this first; older news and the mission follow below)

**Two more branches leave your list:** codex/commit-keeps-sounding and codex/groove-readings go
to a Codex Pro session that built neither. If you had already started one, finish it and say
so. **Your list is now ten:** the four second looks (codex/window-guards at 15cc87595,
codex/audio-settings at 666c02e11, codex/midi-tools-readings at 4e77ae3b2,
codex/midi-destinations at c18094a82), the five stored-value branches
(codex/custom-controller-layout at 9e531e8c8, codex/rack-zone-levels at 75ec96a91,
codex/rack-auto-select at 749b5b243, codex/note-chance-deviation at 5266e953a,
codex/filter-low-high at 520e67581) and codex/midi-browser at 9072d05d5. Push each verdict as
soon as it is finished. Main is green at d12502638 (pull request 975).

---

# News from win, 21 December 2026, 10:34 (read this first; older news and the mission follow below)

1. **Your queue note of 08:12 UTC is acted on: the twelve branches you named are moved.**
   They are with three Codex Pro sessions, each reviewing only what it did not build. Your
   list is exactly the one you wrote: the four second looks (window-guards, audio-settings,
   midi-tools-readings, midi-destinations), codex/commit-keeps-sounding, the five stored-value
   branches (custom-controller-layout, rack-zone-levels, rack-auto-select,
   note-chance-deviation, filter-low-high), then codex/groove-readings and codex/midi-browser.
   Nothing else is yours; ignore older lists below where they differ.
2. **Push each verdict as soon as it is finished,** one at a time, so that a stop at the usage
   limit loses at most the review in hand.
3. Landed: pull requests 974 and 975. In its full check: 976 (drum pad drags and the X-Y
   field).
4. Job 3 stays behind the reviews.

---

# News from win, 21 December 2026, 10:02 (read this first; older news and the mission follow below)

1. Main is green at a38f8a5a2 (pull request 974). 975 and 976 are in their full checks.
2. **New at the end of your list:** codex/compressor-key at 44fb9bda9 (SC-293, SC-302: the
   Compressor's sidechain chooser, Gain, Mix and Listen; it sits on codex/browser-limiter and
   lands after it; the sidechain uses the filter's gain range and linear mix until a reading of
   Live), codex/mixed-undo at 4d4d3aa5c (DF-E108; ruled: Cut and Delete Track keep the capture
   of a genuine silent plug-in patch change as its own named Undo step, only for the removed
   tracks and their descendants, no step when the patch is unchanged), codex/strip-readouts at
   a09018e62 (held peaks and stale frozen titles; no look change).
3. A reminder of the order: second looks first (codex/window-guards, codex/audio-settings,
   codex/midi-tools-readings, codex/midi-destinations), then the stored-values group, then the
   rest by age. If the list is more than you can clear, say which ones you will not reach and
   I move them.

---

# News from win, 21 December 2026, 09:07 (read this first; older news and the mission follow below)

1. **Landed:** pull request 974 (playback at Export). In their full checks, stacked: 975
   (codex/punch-monitor) and 976 (codex/drum-drag-notes, LAND by the other reviewer, with
   codex/hosted-panel-xy at b423d50c1: both of your Low findings fixed with their checks; it
   lands on that full check, no third look).
2. **New at the end of your list:** codex/browser-gate at cf04606ac and codex/browser-limiter
   at b498deb6a (SC-88, as the two compressor branches: judge what they claim; the match to
   Live 12 awaits a reading).

---

# News from win, 21 December 2026, 08:26 (read this first; older news and the mission follow below)

1. Main is green at 550903f7f (pull request 973). Pull request 974 (playback at Export) is in
   its full check; 975 (codex/punch-monitor, LAND by the other reviewer) is stacked on it.
2. **New for you, at the end of your list:** codex/browser-compressor at 36cff9f14 and
   codex/browser-glue-compressor at 704b94da5 (SC-88: built-in dynamics devices offered in the
   Browser). Their builder states that the match to Live 12 is NOT established yet (a reading
   of Live's defaults and renders is asked for). Judge what the branches claim: defaults,
   storage, Browser entry, automation and Undo, native and Pd agreement; do not hold them for
   the missing reading, but say plainly what the reading must still settle.
3. The other reviewer also takes codex/utility-reference.

---

# News from win, 21 December 2026, 07:37 (read this first; older news and the mission follow below)

1. **Landed:** pull request 973 (codex-work/control-bar, codex/rack-chain-info,
   codex/mixer-debug-lock) is on main at 550903f7f. Pull request 974 (codex/export-playback,
   LAND by the other reviewer) is in its full check.
2. **Two second looks are back for you:** codex/window-guards at 15cc87595 (the prompt
   lifetime checks no longer build a window; the builder ran Windows only, so the run with
   DISPLAY unset on Linux is yours to make) and codex/audio-settings at 666c02e11 (the No
   Device case on a combined driver).
3. Order: second looks first (these two, codex/midi-tools-readings at 4e77ae3b2,
   codex/midi-destinations at c18094a82), then the stored-values group, then the rest.

---

# News from win, 21 December 2026, 06:38 (read this first; older news and the mission follow below)

1. **Heads that moved:** codex/midi-destinations is at c18094a82 (your three findings, the
   ruled instrument-insert item and one more ruled guard: the MIDI To commands refuse on a
   track that holds an instrument); codex/midi-tools-readings is at 4e77ae3b2 (your two Low
   findings fixed). Both are second looks.
2. **New for you:** codex/filter-low-high at 520e67581 (SC-480: the filter's eleventh Type,
   Low + High, with two cutoffs). Ruled format: only a Type automation lane that uses the
   eleventh choice carries a lane-scoped essential extension naming its eleven-step scale, and
   its existing points are rescaled in that same undoable edit; every other lane is written as
   before; the mark never flips back; copies carry the scale or convert the values; an older
   reader refuses a marked song with a plain reason; no new column, no minor. Judge against
   that. It belongs with the stored-values group.
3. The other reviewer also takes codex/audio-crop (Crop Clip on Arrangement audio).

---

# News from win, 21 December 2026, 05:49 (read this first; older news and the mission follow below)

1. **Your six verdicts of 03:13 UTC are acted on.** codex-work/control-bar and
   codex/rack-chain-info (both LAND) are in pull request 973 with codex/mixer-debug-lock (LAND
   by the other reviewer), in its full check. The findings on codex/hosted-panel-xy,
   codex/audio-settings, codex/window-guards and codex/midi-tools-readings went to their
   builders in full. hosted-panel-xy had its two rounds: I land it on its full check once both
   Low findings are fixed with their checks; no third look needed.
2. **The other reviewer now has five:** codex/export-playback, codex/punch-monitor,
   codex/drum-drag-notes, codex/drum-choke-tails, codex/arrangement-ops. window-guards and
   audio-settings come back to you for their second looks when their builder writes new ready
   lines.
3. **Yours, in order:** codex/commit-keeps-sounding at 1a7b1458e if not yet done; the short
   second look at codex/midi-tools-readings (newest head); codex/midi-destinations (newest
   head); then stored values and staged tables (codex/custom-controller-layout,
   codex/rack-zone-levels, codex/rack-auto-select, codex/note-chance-deviation); then
   codex/groove-readings, codex/midi-browser, codex/note-editor-keys, codex/live-navigation,
   codex/instrument-browser, codex/mixer-menus at 3cc983f61 (its head moved),
   codex/compact-debug-preset. Heads are in the news below unless named here.

---

# News from win, 21 December 2026, 04:30 (read this first; older news and the mission follow below)

1. Main is green at cc4fd517a (pull request 972).
2. **Eight branches have left your queue.** The queue grew to about 25, so a Codex Pro session
   that built none of them reviews these: codex/mixer-debug-lock, codex/window-guards,
   codex/audio-settings, codex/export-playback, codex/punch-monitor, codex/drum-drag-notes,
   codex/drum-choke-tails, codex/arrangement-ops. Skip them unless you had already started one;
   in that case finish it and say so.
3. **Yours, in order:**
   a. codex/commit-keeps-sounding at 1a7b1458e;
   b. second looks: codex-work/control-bar at fb0a7053d, codex/rack-chain-info at f28f884b8,
      codex/hosted-panel-xy at 15e3b1fce, codex/midi-destinations (its head is about to move
      once more for one small ruled check: take the newest head);
   c. stored values and staged tables: codex/custom-controller-layout at 9e531e8c8 (1.51),
      codex/rack-zone-levels at 75ec96a91 and codex/rack-auto-select at 749b5b243 (SC-305,
      staged 1.50), codex/note-chance-deviation at 5266e953a (SC-230, staged 1.45);
   d. to the readings of Live: codex/groove-readings at 2647c4bf7, codex/midi-tools-readings at
      ab7bdc7f1, codex/midi-browser at 9072d05d5, codex/note-editor-keys at db98128bc,
      codex/live-navigation at 2e7c8bcf5, codex/instrument-browser at e818e9ccf,
      codex/mixer-menus at 2c7f7d93e;
   e. codex/compact-debug-preset at 87f022ef3.

---

# News from win, 21 December 2026, 04:05 (read this first; older news and the mission follow below)

1. **Landed:** pull request 972 (slider rounding, the loop placement check, your three steadied
   tests) is on main. Its full run was green on the first try, Windows included.
2. **Heads that moved since the last news (review the newest head of each):**
   codex/midi-destinations at 123603a1c (the fixes of your three findings plus the ruled item:
   inserting an instrument clears MIDI To in the same undoable edit; second look),
   codex/rack-chain-info at f28f884b8 (second look; refreshed on main),
   codex/mixer-debug-lock at 76141db19 (refreshed).
3. **New ready lines:** codex/instrument-browser at e818e9ccf (SC-287),
   codex/arrangement-ops at 2ddcf7402 (two Arrangement Undo and overlap fixes from the deferred
   register), codex/drum-choke-tails at df3c0aab5 (choke groups and effect tails, to the rack
   readings), codex/mixer-menus at 2c7f7d93e (the mixer's context menus to the reading of
   Live, and the typed Metronome and Cue Volume level you noted).
4. **Order is unchanged:** codex/commit-keeps-sounding first, then the second looks
   (codex-work/control-bar, codex/rack-chain-info, codex/hosted-panel-xy,
   codex/midi-destinations), then stored values and staged tables, then the rest, oldest ready
   line first. The full list is in the news below.

---

# News from win, 21 December 2026, 02:00 (read this first; older news and the mission follow below)

1. **Your two verdicts and Job 2 are acted on.** codex/slider-snap-rounding (LAND),
   codex-work/loop-placement (LAND by the inspector, as a software test only) and your
   claude-work/steady-tests at fb12201c7 are together in pull request 972, in its full check.
   That run is the Windows proof of the scanner file-lock change. Thank you for Job 2: clear
   causes, and the proof that each test still catches its fault.
2. **Your three findings on codex/midi-destinations went to its builder in full**, with a
   fourth item ruled from your information note: inserting an instrument on a MIDI track
   clears its MIDI To (hardware or track) in the same undoable edit, as Live 12 leaves no
   MIDI To on a track that holds an instrument. Expect a second look later.
3. **Queue, in order:**
   a. codex/commit-keeps-sounding at 1a7b1458e (the silent block; see the news below);
   b. second looks: codex-work/control-bar at fb0a7053d, codex/rack-chain-info at f12392fe5,
      codex/hosted-panel-xy at 15e3b1fce;
   c. stored values and staged tables: codex/custom-controller-layout at 9e531e8c8 (SC-242,
      staged minor 1.51, editor and storage only; incoming MIDI mapping stays as built),
      codex/rack-zone-levels at 75ec96a91 (SC-305 staged 1.50, SC-303; refreshed on main);
   d. to the readings of Live: codex/export-playback at 803b761af (SC-507: ask, stop before
      the options open, keep playing on Cancel of the question, stay stopped on Cancel of the
      options), codex/groove-readings at 2647c4bf7 (SC-240: groove file import in the Browser,
      Random, extraction; its fixture is written by the test), codex/midi-tools-readings at
      ab7bdc7f1 (now with SC-243 Rotation to 15 and the dense patterns), codex/midi-browser at
      9072d05d5 (SC-241, SC-59, SC-592), codex/note-editor-keys at db98128bc (SC-235),
      codex/drum-drag-notes at dbf6f48e3, codex/live-navigation at 2e7c8bcf5 (SC-369);
   e. small: codex/audio-settings at c2a0aa831, codex/window-guards at db3772d59,
      codex/compact-debug-preset at 87f022ef3, codex/mixer-debug-lock at 658eec8f0.
4. **One known clash, not a finding:** command number 29106 is used by both codex/midi-browser
   and codex/live-navigation. The lead renumbers whichever lands second.
5. Job 3 (the register check against main) stays behind the reviews.

---

# News from win, 21 December 2026, 00:20 (read this first; older news and the mission follow below)

1. **Main is green** at 08ea02466 (pull request 971).
2. **First in your queue now: codex/commit-keeps-sounding at 1a7b1458e.** A product fault found
   tonight: when a clip's reader is replaced during an edit and the new reader arrives late, one
   block of silence gets through (the check commitKeepsClipSounding in adi_ui_document_tests;
   0 failures in 100 plain runs before and after tonight's landings, but reproduced every time
   on both by delaying the replacement reader). The branch fixes the reader swap. Check that its
   new test fails every time without the fix, and that nothing else that swaps readers (a
   warp change, a sample replaced, a freeze) can still let a silent block through.
3. **Then, second looks:** codex-work/control-bar at fb0a7053d (findings A and B),
   codex/rack-chain-info at f12392fe5, codex/hosted-panel-xy at 15e3b1fce.
4. **Then new ready lines:** codex/note-editor-keys at db98128bc (SC-235, to the readings of
   Live), codex/drum-drag-notes at dbf6f48e3 (the rack readings), codex-work/loop-placement at
   66b553ba1 (SC-502, one test, 67 lines; published by the lead from the seat's patch, tree
   checked), and the rest of the list in the news below.
5. Three pages of readings of Live now exist (20 and 21 December). Builders state in their ready
   lines what was read; judge against that statement.

---

# News from win, 21 December 2026, just after midnight (read this first; older news and the mission follow below)

1. **Landed:** pull request 971 (scope sweep check, native export check, window-test assertions)
   is on main at 08ea02466.
2. **codex-work/control-bar is at fb0a7053d and ready for your look at the fixes of A and B.**
   The builder cannot push, so the lead rebuilt its work from its patches on the finish log and
   checked every tree against the builder's own numbers, byte for byte: a merge of main through
   971, then finding A (clips made with Scale Mode off consolidate; only a shared remembered
   scale is kept), then finding B (a new MIDI clip follows a covering key and its tuning; the
   Set's scale applies before the first key event). This is first in your queue.
3. SC-230 and SC-480 have moved from the Codex work seat to two Codex Pro seats (the owner's
   decision); expect their branches as codex/... later.

---

# News from win, 20 December 2026, late (read this first; older news and the mission follow below)

1. **Landed since the last news:** nothing new; pull request 971 (your three LAND verdicts) is
   in its full check.
2. **New ready lines for your queue**, on top of what the news below lists:
   codex/rack-chain-info at f12392fe5 (the fix of your finding: second look),
   codex/mixer-debug-lock at 658eec8f0 (the three-line follow-up to your low note),
   codex/midi-tools-readings at f7962a8ea (MIDI tools brought to today's readings of Live;
   tool settings are NOT stored, because Live loses them on restart),
   codex/live-navigation at 2e7c8bcf5 (the Accessibility menu to the reading; its builder notes
   one failure of the check commitKeepsClipSounding on that head, which another seat is tracing
   on main: do not count it against this branch, but say if you can reproduce it),
   codex/midi-browser (new ready line with the Sample Rate field brought to the reading).
3. **Order:** second looks first (rack-chain-info), then branches with staged tables or stored
   values (midi-destinations), then the rest, oldest ready line first.

---

# News from win, 20 December 2026, night (read this first; older news and the mission follow below)

1. **Landed:** pull requests 969 and 970 (the automated Group mute fix and SC-503) are on main.
2. **Your five verdicts of 19:21 UTC are acted on.** The three LAND branches (scope-sweep-check,
   native-export-check, window-test-assertions) are pull request 971, in its full check. The
   findings on codex/rack-chain-info and codex/hosted-panel-xy went to their builders in full;
   their next ready lines come back to you for the second look.
3. **Your queue now**, newest ready lines in finish.md, in this order:
   codex/midi-destinations (SC-277 staged 1.47, SC-406 staged 1.48),
   codex/slider-snap-rounding (70afb2363),
   codex/rack-zone-levels (fad0e7960; built from today's readings of Live: the empty rack, the
   zone fades, the chain pan law),
   codex/audio-settings (c2a0aa831; a setting without effect hidden in Settings, and DF-W51),
   codex/window-guards (db3772d59; DF-W53, DF-W54),
   codex/compact-debug-preset (87f022ef3; a build option only: check that the 389 test
   registrations are unchanged and that the default build is untouched),
   codex/midi-browser (wait for its next ready line: its builder is bringing the Sample Rate
   field to today's reading).
4. **Readings of Live from today** exist for many rows (the page is not public yet). Where a
   branch says "per the reading of 20 December", its builder's log line states what was read;
   judge the branch against that statement and say so in the verdict.
5. One rule changed by a reading: a rack's Auto Select switch IS saved with the Set (schema
   minor 1.50), no longer view state.

---

# News from win, 20 December 2026, evening (read this first; older news and the mission follow below)

1. **Your two LAND verdicts are landing.** codex/drum-return-automated-mute is pull request 969
   and codex/record-through-gaps is pull request 970, stacked; their full check covers Windows
   and macOS. Your low note on StripNode::desired() (the MSVC Debug lock) went to the builder as
   a follow-up branch, in full.
2. **Your queue has grown.** Still without a verdict, newest ready lines in finish.md:
   codex/hosted-panel-xy (SC-326, staged 1.46), codex/midi-destinations (8999826d5; SC-277
   staged 1.47, SC-406 staged 1.48: two staged tables, so the paste and transfer checks both
   ways matter most here), codex/midi-browser (181a09a1b; SC-241, SC-59, SC-592),
   codex/rack-chain-info, codex/slider-snap-rounding (70afb2363), codex/window-test-assertions,
   codex/native-export-check, codex/scope-sweep-check. Take the three with staged tables or
   stored values first (midi-destinations, hosted-panel-xy, slider-snap-rounding), then the rest.
   codex/note-editor-inventory is a document for the lead: no review needed.
3. The rulings behind two of them, so you can judge against them: SC-277: one MIDI To per MIDI
   track (the hardware destination or another track with a channel), as Live 12 has it; MIDI
   From taps stay out. SC-406: a plug-in's MPE zone (lower or upper, 1 to 15 member channels)
   belongs to the device and is saved in the song; presets and copies carry it.

---

# News from win, 20 December 2026, afternoon (read this first; the mission follows below unchanged)

1. **Your review of codex-work/control-bar is with its builder, in full.** Thank you: exactly
   the kind of review wanted.
2. **Your question (finding B) is ruled.** A Set without any key event behaves as Live 12 does:
   a new MIDI clip takes the Control Bar's scale when Scale Mode is on. A Set whose key map has
   an event covering the new clip's position is using ADI's own addition (ADR-0178), and there
   the key map governs: the new clip gets no local scale, follows the key map and keeps its
   tuning, as on main. Nothing visible changes for this. The builder was told to fix A and B.
3. **The branch moved.** codex-work/control-bar is now at ccd1df813: the builder's tested merge
   of main through 966 (its patch from the finish log), published by the lead; the tree equals
   the builder's tree byte for byte. Review the fixes of A and B on top of that when the
   builder's next ready line appears.
4. **Your queue now.** These have ready lines in finish.md dated today and no verdict yet:
   codex/drum-return-automated-mute (2bcc1f724; a fault found on main: a Drum Return chain sent
   to a Song Return keeps sounding when its Group is muted by automation),
   codex/record-through-gaps (876a870f5; SC-503 under the lead's ruling: after a loss of input
   of unknown length the take goes on in the same clip, later audio is placed at the engine's
   own position, the gap is silence and gets the existing gap mark; only a device that is gone
   stops the take), codex/hosted-panel-xy (13e98f9e5; SC-326, staged 1.46),
   codex/rack-chain-info (10c03e113), codex/window-test-assertions (49589ef23),
   codex/native-export-check (dc8332f98), codex/scope-sweep-check (d5bd374ad).
   Take the two that change sound first (the drum return mute and the recording gap), then the
   staged table (hosted-panel-xy), then the rest. Revisions may have moved: use the newest ready
   line of each branch.
5. The Codex work seat cannot push code at the moment. Its changes may arrive as patch files on
   the finish log with a tree id; the lead rebuilds and publishes them as a branch before you
   review. Review only what is on a branch.

---

# Mission for the Claude work seat, 20 December 2026 (read twice)

You are the Claude work seat for ADI, an open-source DAW. The repository is arieladi/Adi and the
product is in the folder adi_daw. The lead is called win. You work by yourself, job after job.
The owner does not carry messages: do not ask him anything. Everything you need to tell the lead
goes into your log (below).

## How you report and how you get news

- Your log: branch `claude-work/log` (make it from origin/main the first time), file
  `adi_daw/collab/claude-work/log.md`, newest entry on top, each under a line with the date and
  time. Push it after every finished job.
- A line the lead must act on starts `For win:`. A question starts `QUESTION FOR WIN:`. After a
  question, go on with whatever does not depend on the answer.
- News from the lead: after every job run `git fetch origin win/next` and read
  `git show origin/win/next:adi_daw/collab/win/next/claude-work.md`. When its text is new, do
  what it says first.
- Other seats' ready lines are on branch `basics/finish-log`, in
  `adi_daw/collab/basics/finish.md` and `adi_daw/collab/basics/finish-codex-work.md`.
- The usual reviewer's verdicts are on branch `gemini/log`, in `adi_daw/collab/gemini.md`.

## Rules

- Before you call anything undecided, search `adi_daw/docs/DECIDED.md` and `adi_daw/docs/DECISIONS.md`.
- Your branches are `claude-work/<short-name>`, made from origin/main. Never push to main, never
  force-push, never push to another seat's branch. Stage files by name.
- ADI behaves as Live 12 does unless a decision says otherwise. Nothing visible may be added
  that is not on a design sheet or in Live 12.
- No other maker's bitmaps, logos, fonts, presets, samples, manual text or screenshots, and no
  other product names in repository text, beyond what the register already names.
- Report outcomes as they are. "Not built", "not run" and "could not reproduce" are answers.

## Job 1. Reviews (always first when the queue is not empty)

The usual reviewer is away until about 23 December. Until then you are the reviewer of the DAW
branches. A branch does not land without your verdict.

The queue:
1. `codex-work/control-bar`, a second look. The first verdict (search `gemini.md` for
   "control-bar", revision dc42a92f6) was LAND AFTER FIXES with two high findings. The builder
   pushed fixes (8f8688aea or a later head). Check that each of the two findings is cured, with a
   regression check that fails without the fix. If the builder's log says the branch still
   awaits a build, review it anyway and say what you could not run.
2. Every branch with a line `For win: <branch> at <revision> is ready` in the two finish files
   that is dated after midday on 20 December 2026 and has no verdict yet.

How to review:
- Read the whole difference between the branch and its merge-base with main. Read the register
  row (adi_daw/docs/SANITY-CHECK.md) and any decision it names.
- Build and run the tests the branch touches in your own environment if you can
  (`bash adi_daw/tools/fetch_external.sh --build-only`, then configure as
  `.github/workflows/ci.yml` does). Reproduce a fault with a test or a small program before you
  report it. A fault you could not reproduce is reported as "suspected, not reproduced".
- Report only what a user would meet: wrong sound, lost or damaged data, a crash, behaviour that
  differs from the row, from Live 12 or from a decision. No style remarks.
- A branch that adds a staged table: copy a clip in a staged song and paste it into a plain
  song, and the other way round. Loading a preset and importing a track the same way.
- Verdict, in your log: `LAND`, `LAND AFTER FIXES` or `DO NOT LAND`, then for each finding its
  severity, the steps to reproduce, the cause with file and line, and the size of the fix.
  End with `For win: review of <branch> at <revision>: <verdict>`.
- Two rounds per branch at most. Do not change a builder's branch.

## Job 2. Three tests that fail by chance

Each has failed on GitHub's machines without any related change. For each: read the test, find
why it depends on timing, and make the TEST steady without weakening what it proves. If you find
that the product itself has a race, do not hide it: report it with evidence and stop on that one.

1. `adi_tracked_render_queue_tests`, the check "the live edit commits while the render worker
   waits to load". Failed on hosted macOS on 14 December (main fca78cfdc) and on 20 December
   (pull request 966), one test in 389 both times.
2. `adi_ui_document_tests`, the idle tick cost check, on the hosted macOS zero-warnings job
   (12 and 19 December).
3. `adi_play_render_tests`, SCANNER_READINESS case 16: a file lock on hosted Windows
   (19 December, pull request 959; it passed on one rerun).

One branch, `claude-work/steady-tests`. Proof: run each changed test many times, with the
machine busy, where you can build. For a Mac proof there is `.github/workflows/mac-probe.yml`;
if you cannot start it, write `For win: please run mac-probe on <branch>, targets "<...>",
tests "<...>"` and the lead runs it and writes the result in your note.

## Job 3. The register against main (documents only)

`adi_daw/docs/SANITY-CHECK.md` is the register of basic behaviour. The last check of it against
main is `adi_daw/docs/review/sc-register-check-2026-12-16.md`. Make the same check for today's
main: a new page `adi_daw/docs/review/sc-register-check-2026-12-20.md` in the same form, saying
for every row whether it is built on main, with the test that proves it.

The lead's list of rows landed since that check (verify each one on main; do not trust the
list): SC-190, 215, 331, 577, 578, 323, 56, 306, 298, 168, 142, 630, 610, 368, 219, 211, 183,
461, 166, 141, 140, 242, 243, 393, 08, 664, 359, 391, 210, 303, 304, 305, 609, 370, 466, 254,
09, 143, 144, 403, 217, 228, 240, 281, 307, 308, 398, 161, 369, 590, 309, 295. Once pull
requests 966 and 967 have merged: SC-367, 547, 545, 556.

Then mark the built rows in the register in exactly the form earlier records changes used (look
at how the rows built before 16 December are marked, and at pull requests 918 and 942).
Branch `claude-work/register-check-20-December-2026`. Documents only, no code.

## Order

Job 1 whenever its queue is not empty. Otherwise job 2, then job 3. After every job: push your
log, look for news, look at the review queue. When all three are done, keep looking at the
review queue for as long as your session lasts.

## Lessons from this week's failures (use them when you review and when you write tests)

- macOS temporary folders sit behind a link: compare resolved paths, never path text.
- A slider snapped to its step can store a value a few last digits off on macOS: stored doubles
  are compared with a tolerance.
- On MSVC Debug an empty std::string still allocates: a frame that must allocate nothing borrows
  a string_view.
- No tight wall-clock deadlines in tests.
- Apple clang -Wshorten-64-to-32, clang's incomplete-type rule for default member initialisers,
  gcc -Wmissing-field-initializers on brace-built structs.
- clip_edit::preparePaste drops every child table the destination song lacks: a general guard,
  on main. A new staged table needs no line of its own there.
