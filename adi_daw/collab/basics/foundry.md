# The Foundry

Foundry D1 is complete at `basics/foundry-chain` `786c86ec7`. Linux Debug Werror and native Windows Debug `/WX` verification passed.

29 November 2026. Foundry D1 started. Source is ADR-0257 d7–10, ADR-0270, ADR-0271 and `docs/DREAM-INTAKE.md` §4 D1 and §7.

| Item | Branch and head | What changed | How it was proved | State |
|---|---|---|---|---|
| D1.1 session | `basics/foundry-chain` `d440fe98e` | One start consent for a uniquely owned folder, a stopped-transport heavy job, background cancellation, time and disk limits, and whole-folder Trash. The Window seat’s existing backup Trash adapter supplies the recycle-only native operation. | The headless strict build passed consent, admission, Stop, limits and Trash tests. Removing the post-consent directory check reproduced the folder-replacement failure. | PR requested. Native MSVC verification is tracked below. |
| D1.2 seeded walk | `basics/foundry-chain` `c1616c6eb` | Read OneShot’s declared writable controls and keep all 41 settings. The stable seeded rules vary selected pitch, envelope, gain and filter controls and carry the rest at their defaults. | The Werror native-runtime test passed. Ignoring the seed failed the distinct-patch assertion. The built-in Sampler inventory has 24 controls. | PR requested. |
| D1.3 offline render | `basics/foundry-chain` `64685cc36` | Render a named C4 note and explicit duration through the native device in the offline graph at the requested project rate. Publish a fresh stereo float WAVE and hash the complete file with BLAKE3. | Four focused Debug Werror suites passed. The actual 44.1 kHz graph is silent before the scheduled note. Removing NoteOn failed the audible-onset check. The WAVE test verifies exact samples, cancellation and collision refusal. | PR requested. |
| D1.4 recipe | `basics/foundry-chain` `952566ea6` | Versioned readable recipe records the native instrument, every exposed setting, seed, source hash, note, project rate and engine build. The sidecar binds the sound filename and its BLAKE3. | Debug Werror passed replay with identical full WAVE bytes on this machine, including all PCM values. Changing cutoff during replay and bypassing the source identity check each failed a regression. | PR requested. |
| D1.5 quality | `basics/foundry-chain` `fbb639c61` | Reject silence, clipping at samples and true peaks, boundary or isolated clicks, per-channel DC and near-duplicates. Return a reason and the matching kept sound when applicable. | Debug Werror covered every class. Disabling duplicate rejection failed the gain, padding and small waveform change regression. A 96-candidate OneShot assay passed all 96 through the gate at seed 20261129. | PR requested. |
| D1.6 kit | `basics/foundry-chain` `09157e80d` | Build a fresh template and audition clip with a single Sampler mapped to MIDI keys 36–47. Its trace binds each slot and key to relative audio and recipe names and both digests. The engine device and its host adapter are the existing files changed. | Debug Werror reopened and played all twelve pitches, verified legacy Sampler behavior, and checked the clean Undo baseline. The pre-mapping host failed the twelve-slot regression. A full run with one consent checked all twelve byte-identical replays and the original project file, digest, and Undo head unchanged. | PR requested. |
| D1.7 listing | `basics/foundry-chain` `322f49da6` | The existing Browser worker mounts Foundry under Places when a session root exists. Verified pairs are searchable and previewable, the template opens from its ordinary file row, and the model resolves each recipe. The Window seat’s Browser and app library worker reuse the existing look. | Debug Werror tested native Browser indexing, missing partners, same-size edits, cancellation, all twelve real files, the actual template row and independent recipe lookup. | PR requested. |
| D1.8 journal | `basics/foundry-chain` `786c86ec7` | Flush the started recipe before rendering, then record what was kept or dropped and why. Keep duplicate ordinals, durations and a terminal summary. Validate the existing Browser and kit file inputs against redirected paths. | All ten Foundry Debug Werror suites passed. The full run matched journal entries to the twelve digests and replayed each file independently. Removing the journal tail guard failed the corrupt-tail regression. An interrupted attempt retains its last durable Started row. | PR requested. |

## Reservations

Reserve: the Foundry D1 plan row under DF-R2 and stable command IDs for Start Foundry, Cancel Foundry and Discard Foundry when the window work starts. The template uses existing Store ops and versioned Sampler state. No Store schema minor or new Store op is needed for this implementation.

## For the director

A. The opening picture needs to show where the user starts a session and sees its destination, disk and time limits, and the single consent. I recommend showing the scope beside Start.

B. The job picture needs to place stopped transport, progress, Cancel and a budget stop. I recommend the shared background-job surface wherever that picture places it.

C. The Browser picture needs to place completed and partial sessions, playable sounds, each recipe, the kit, and Discard Session. The current Browser uses ordinary Places and preview rows. The picture needs to decide the session display name, how a selected sound opens its recipe, and where the whole-session discard action sits. I recommend one group per session with the full recipe available from the selected sound, and a discard action on the group. The Browser scans the default Foundry folder under ADI application data.


## Measurements

Linux Debug Werror, seed 20261129, bundled Snare Dry and 48 kHz stereo float WAVE. Each C4 lasts half a second in a one-second rendered file. The kit run attempted and kept twelve sounds. No AI model or hosted plugin was used.

| Measurement | Result |
|---|---|
| Offline render per one-shot | 15.982 ms mean, 14.269–22.390 ms range. All twelve renders took 191.784 ms. |
| Complete session | 2.233 s from start to worker exit, including quality checks, audio and journal writes, and the template. |
| Twelve sounds and recipes | 4,609,128 WAVE bytes plus 42,036 recipe bytes, 4,651,164 bytes total. |
| Full twelve-sound session | 19,094,588 bytes including the template, source and journal. The filesystem allocated 19,132,416 bytes including directories. |
| Projected three hundred | 116,279,100 bytes for sounds and recipes at this rate and duration. Twenty-five complete sessions of this size would use 477,364,700 file bytes. |
| Replay on the same build and machine | All twelve full WAVE files matched byte for byte. Zero changed PCM samples and zero peak absolute sample difference. |

| Native instrument | Writable controls | Seeded quality-gate assay |
|---|---:|---|
| OneShot | 41 | Production bounded rules passed 96/96 on the bundled snare. |
| Sampler | 24 | In a separate fixed-source probe, bounded settings passed 31/32, with one near-duplicate. A uniform full-range walk passed 17/32, with 14 below the level floor and one clipping. |

The counts exclude OneShot's one sample slot and Sampler's thirty-two sample slots. Writability was checked by setting and reading back each declared control. The Sampler probe used six varied controls, seed 20261129, 48 kHz stereo, fixed note and one-second files. The results measure these rules and this source against the Foundry gate.

## Verification

At `786c86ec7` the Linux Debug Werror build succeeded for the native app. All 35 focused tests passed, including the ten Foundry suites and all 19 window suites with no display. All three acceptance suites and the six repository validators also passed. Foundry's eleven source and ten test translation units passed an additional `-Wshadow` syntax check. A fresh extraction of the kit resolved all twelve project-relative media files and passed SQLite integrity checking.

The exact `786c86ec7` source built the native app with MSVC 19.44 Debug `/WX` on Windows Server 2022. All ten Foundry tests passed, including byte-exact replay of the twelve Windows-generated sounds. The build added `/bigobj` to CMake's normal flags and retained `/EHsc`. [Successful Windows run](https://github.com/arieladi/Adi/actions/runs/46268136922)

The initial native run stopped at C1128 because the landing stack's `src/adi/ui/project_document.cpp` exceeded COFF's Debug section limit. The first retry replaced CMake's default C++ flags and hit C4530 in the EQ dependency because `/EHsc` was missing. The successful run appended `/bigobj` while preserving those defaults. [Initial run](https://github.com/arieladi/Adi/actions/runs/46265909951) · [First retry](https://github.com/arieladi/Adi/actions/runs/46267650860)

## Landing with the Sampler zones

The pending `basics/oneshot-sampler-chain` has SC-483’s full Sampler zone stream. A dry merge found a new conflict in `src/adi/pd_builtins/native_devices.hpp` and two pre-existing conflicts also found without Foundry, in `src/adi/sample_slots.hpp` and `tests/test_ui_document.cpp`. The automatic merge of `native_devices.cpp` retains two `SamplerNative::pumpMainThread` definitions. Keep one definition and both native method sets.

When the zone stream lands, give explicit `zones` state precedence over the delivered kit’s `state.slotKeys`. The fallback is needed to reopen this kit and to preserve its twelve keys when a future zone is edited and undone. Subsequent kits can write the official `zones` stream. Verify both state delivery orders and all twelve pitches.

SC-482 on the same chain expands OneShot from 41 to 83 controls. Preserve the 41-control v1 recipe vocabulary for Browser reads and version the writer for the expanded instrument. A merge that validates v1 against the expanded live inventory would hide all twelve delivered pairs. Verify Browser listing with a delivered v1 recipe when landing the two chains together.
