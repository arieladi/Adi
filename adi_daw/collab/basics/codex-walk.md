# ADI Windows real-window walk

30 November 2026, Salon-TV. Tested origin/main at `b93e940e84d934a4505823370d01a101363d1d8c`. The x64 Release build of `adi_app` succeeded with MSVC 19.44.35229.0, CMake 3.31.6-msvc6, Ninja, JUCE and Pd enabled. The checkout, build, fixtures, projects and fresh `ADI_HOME` were under `D:\ADI-codex-walk-920000c2`. The desktop checks showed no Ableton Live window or input activity during the observation windows before launch.

Windows 11 IoT Enterprise LTSC 24H2, build 26100.9974. ADI used Windows Audio, with CABLE Input as playback and CABLE Output as capture (VB-Audio Virtual Cable), stereo 1/2, 48 kHz, 480 samples. ADI reported 10 ms in and 10 ms out, with 0 ms Driver Error Compensation. [Audio settings](codex-walk-evidence/01-audio-settings.jpg)

## 1. Recording — FAIL

Recorded the same arrangement range three times with Loop off. Track 3 played a 48 kHz stereo click with a 500 ms beat interval, placed at 1.1.1 with Warp and import fades off. Track 4 was armed on Ext. In 1/2 with Monitor Off. Insertion was 5.1.1 (8 s), brace 5.1.1–9.1.1, Punch-Out on.

| Take | WAV duration | Clicks detected | First onset from file start | Onset against the arrangement grid |
| --- | ---: | ---: | ---: | ---: |
| 0001 | 2.190 s | 5 | 133.938 ms | +113.938 ms |
| 0002 | 8.000 s | 16 | 133.938 ms | +113.938 ms |
| 0003 | 8.000 s | 16 | 133.938 ms | +113.938 ms |

All subsequent clicks in each file were 500.000 ms apart. I detected the first sample at or above 0.03 full scale in either channel per click. The source itself crossed that threshold 0.021 ms after each beat. ADI placed all three starts 20.000 ms before bar 5 and used source frame 0, so I subtracted 20.000 ms from the raw file offsets. This is the end-to-end result for this cable and driver configuration. The cable's own buffering was not independently measured.

The first pass stopped capturing at frame 105120. Playback continued and ADI reported that the driver had reported missing input without a reliable frame count. The next two passes reached punch-out. Both older takes were visible as Previous Take rows, including the shortened first take. [Interruption](codex-walk-evidence/01-input-interruption.jpg) · [Take lanes](codex-walk-evidence/01-take-lanes.jpg)

Repeat the timing result by routing the two cable endpoints as above. Place a 120 BPM click from bar 1 on audio track 3. Arm track 4 with Monitor Off, leave Loop off, place the insert marker at 5.1.1 and set Punch-Out at 9.1.1. Click Arrangement Record. Stop after punch-out, reset to 5.1.1 and repeat twice. Silence track 4's output on later passes to avoid feeding the previous take back to the input. Compare each recorded WAV onset plus its clip start against the 500 ms grid. The missing-input interruption happened on the first pass only under these steps.

## 2. Comping — PASS

Dragged a range from take 0001 and pressed Enter to copy it to the main lane. With Draw Mode enabled, dragged a range from take 0002 directly onto the main lane. The saved ranges were 8.108–9.838 s from 0001 and 11.892–13.946 s from 0002, with take 0003 between and outside the picks. Played track 4 with the original click track muted and captured the cable output. The first 12 audible clicks contained four stronger clicks from the first pick, four about 3.22 dB lower from 0003, then four stronger clicks from the second pick. Both picks and their source assignments were visible in the arrangement and saved state. One Edit > Undo Copy Take to Main Lane removed the second pick, and the next removed the first, leaving 0003 on the main lane. [Both picks](codex-walk-evidence/02-comp-two-picks.jpg) · [First Undo](codex-walk-evidence/02-comp-undo-one.jpg) · [Second Undo](codex-walk-evidence/02-comp-undo-two.jpg)

## 3. Fades — PASS

Both top-corner handles moved into the source clip and back toward their edges, lengthening and then shortening their fades. I saved the song as Roundtrip, closed ADI normally and reopened the saved song. Both fade shapes and handle positions matched. The saved lengths were 2,594.595 ms in and 3,459.459 ms out before and after. [Before close](codex-walk-evidence/03-fades-before-close.jpg) · [After reopen](codex-walk-evidence/03-fades-after-reopen.jpg)

## 4. Save and reopen — PASS

Saved Roundtrip with three takes, both fades, edited EQ, Echo and Color Cab settings, two track-volume breakpoints and two one-bar MIDI clips. Closed ADI normally and reopened Roundtrip. The MIDI clips remained at bars 1 and 4 in their original pink and magenta track colours. The first held C3 and the second held E3. The audio clip and take names, positions, lengths and colours matched. In the reopened window I showed Take Lanes and Automation Mode again to inspect their contents.

A read-only comparison of the saved project rows before close and after reopen matched exactly for all six clips, both event streams, both take lanes, the media references, mixer values, all three devices and their saved parameters and state, and the automation lane and data. Examples of preserved settings include EQ band 3 at 1.60 kHz, +3.2 dB and Q 1.32, Echo Feedback at 42.22%, and Color Cab Dry/Wet at 79% as displayed. [Saved song](codex-walk-evidence/04-saved.jpg) · [Reopened automation](codex-walk-evidence/04-reopened.jpg) · [Reopened lanes, fades and devices](codex-walk-evidence/03-fades-after-reopen.jpg)

## 5. File export — FAIL TO COMPLETE

While the transport was running, opened File > Export Audio/Video with the 24-second click clip selected. The export page showed Main, start 1.1.1, length 12.0.0, 44.1 kHz, 24-bit WAV, Normalize off and No Dither. Playback continued while the options were open. Export opened the native Windows destination chooser. Both computer-use surfaces could see the chooser. The coordinate and Enter attempts returned `failed to activate captured window`. The accessibility action returned `element 1211 is not available in cached app state for ADI.exe`. The render was never submitted, so transport stop at render time, WAV length and level, and external playback remain unverified. I backed up the disposable project database and restarted the isolated test instance to continue. The retry used a fresh song with only the 24-second fixture at unity, and clicking the Save button directly in the freshly opened chooser gave the same activation error. The computer-use blocker leaves the product result unknown.

To reproduce the blocked path, select the 24-second clip, start playback, choose File > Export Audio/Video, leave Main and the 12-bar range selected, and click Export. In the native Export Audio chooser, target its Save button via the captured dialog. [Export options](codex-walk-evidence/05-export-dialog.jpg)

## 6. Built-in devices — FAIL

Dragged EQ and Echo from Audio Effects and Color Cab from Pd Devices onto audio track 3. I moved EQ's Frequency, band Gain, Q and output Gain knobs. I moved Echo's delay, feedback, input, filter, reverb, width, modulation, character and output knobs, enabling Gate, Ducking, Noise and Wobble to move their controls. I moved Color Cab's only visible knob. Double-click reset EQ output Gain to 0 dB, Echo Dry/Wet to 50%, and Color Cab Dry/Wet to 100%. [EQ](codex-walk-evidence/06-eq-reset.jpg) · [Echo](codex-walk-evidence/06-echo-reset.jpg) · [Color Cab](codex-walk-evidence/06-color-cab-reset.jpg)

Opened sheets 4–8 in Chrome. The differences below compare the live controls with [sheet 4](../window/design/proposals/devices-4.html) and [sheet 8](../window/design/proposals/devices-8.html).

- **EQ** shows a Hot-Swap icon, Audition and Hi Quality controls absent from the drawing. Its Stereo mode label is abbreviated. Its band cells and knobs use much smaller, flatter controls than the drawing.
- **Echo** puts the full control set directly on the device card. Sheet 4 describes a compact card with an arrow that opens the full view. The live filter graph and bottom controls take less vertical space. The lower numeric readouts can overlap after turning knobs, particularly the Gate/Ducking threshold and release values and the Noise/Wobble percentages.
- **Color Cab** uses a Size dropdown with work multipliers where the drawing has five size buttons. The device card lacks the drawn Gamma, Smoothing and Pitch knobs and their controls section. The graphic labels read Impulse and Sample colour instead of the captions in the sheet.

Repeat by selecting an audio track, dragging in the three devices from the categories above, and comparing the device cards at the bottom of the arrangement with the two sheets. On Echo, enable each character switch and raise its paired knobs to see the crowding. On Color Cab, inspect the row beside Dry/Wet for the three missing controls.

## 7. Browser — PASS

Added the test folder, chose Samples and entered `grid cli`. The result was `Codex Grid Click 120.wav`. Clicked the Browser waveform to audition. The external cable capture contained 14 clicks, 500 ms apart, peaking at −9.75 dBFS. Dragged the result onto audio track 3 at 1.1.1 and confirmed Import with Warp and fades off. The arrangement displayed the 24-second clip. [Audition](codex-walk-evidence/07-browser-preview.jpg) · [Drop](codex-walk-evidence/07-browser-drop.jpg)

## 8. Mixed Undo and Redo — PASS

Moved the second MIDI clip from bar 4 to bar 6, deleted the first MIDI clip, duplicated the moved clip to bar 7, changed audio track 4 from 0 to −5.64 dB, and added Color Cab to that track. Five Edit > Undo commands removed the device, restored 0 dB, removed the duplicate, restored the first clip, and moved the second back to bar 4. Five Edit > Redo commands restored each edit in its original order. The inspected project rows matched the corresponding original state exactly at all ten steps, including the MIDI note data. [Five edits](codex-walk-evidence/08-edited.jpg) · [Five undone](codex-walk-evidence/08-undone.jpg) · [Five redone](codex-walk-evidence/08-redone.jpg)

## Confirmed failures, worst first

1. Recording landed about 114 ms late with Loop off on the tested cable. An intermittent input interruption also shortened the first pass to 2.19 s.
2. Color Cab is missing three controls drawn on sheet 8, and Echo's lower value readouts can overlap.
