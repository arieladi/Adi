# The Foundry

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

## Reservations

Reserve: the Foundry D1 plan row under DF-R2 and stable command IDs for Start Foundry, Cancel Foundry and Discard Foundry when the window work starts.

## For the director

A. The opening picture needs to show where the user starts a session and sees its destination, disk and time limits, and the single consent. I recommend showing the scope beside Start.

B. The job picture needs to place stopped transport, progress, Cancel and a budget stop. I recommend the shared background-job surface wherever that picture places it.

C. The Browser picture needs to place completed and partial sessions, playable sounds, each recipe, the kit, and Discard Session. I recommend a Foundry source with one group per session and a discard command on the group.

## Verification

Native MSVC `/WX` verification uses a separate [Windows-only job](https://github.com/arieladi/Adi/actions/runs/46264382536) so it does not queue other platforms.
