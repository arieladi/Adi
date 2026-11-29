# Mix View seat

The Focus entry and unsolo rules are confirmed by ADR-0248. ADR-0247 keeps the four channel tag fields, assigns Removed to the selected recipient and stage, and makes Align Apply one timing-offset edit. The clones seat is measuring the two additional scope references.

## FOR THE DIRECTOR

- **Enhanced Spectrogram profile.** Recommend peak cells and time reassignment for the first Enhanced view. A separate frequency-only option can omit its third transform. Please confirm whether an energy-summed view or multitaper belongs in that first version. This gates the Enhanced profile.

- **Scope onset trigger.** Recommend an adjustable rising level trigger on the starred Main channel, with a hold-off and threshold shown in Scope. Please confirm the trigger and whether stereo sensitivity follows the louder channel. This gates the extra trigger mode.
- **Scope layers.** Recommend up to eight visible layers without changing the Focus group. Keep Main and the active channel visible, using group order for the remaining places. Confirm whether L+R means the existing two-trace Stereo view or a separate unity-gain mono sum. This gates overflow selection and that additional projection.

- **Quiet CPU window.** Keep timing deferred until you can give us a quiet window. Recommend matched Release callbacks at the same routing, quality, rate and block size. This gates DF-M3 CPU numbers, Focus FIR's 2.667 ms worst-callback check and the MX-30/MX-36 budgets.
- **Focus Match Apply.** Recommend previewing the new bands for the selected recipient, then using its existing native EQ's free slots and committing one Undo step. Existing bands and automation stay in place. This gates Apply. Match measurement and preview can proceed.
- **Analysis table note.** Recommend leaving the column out until you want a specific note workflow. This gates the note column only. Measured loudness and masker remain separate.
- **No external key (DF-M44).** Recommend keeping the shipped agreement between EQ and Limiter: external detection goes silent when the route disappears, and the UI identifies the missing source. This gates any change to that policy.
- **Native dynamics admission (DF-M28).** Recommend Opto and Filtered Clean first, then internal-key Gate and De-esser after the preset and device-key prerequisites pass review. This gates their Add entries. Which middle-function default order do you want? Recommend EQ → Gate → Compressor → De-esser → Clip/Limiter, preserving existing chain edits.
- **Mix View forms (DF-M47/48).** Recommend the whole-window editor and its optional analyser dock. Confirm any additional detached or docked form after reviewing the Window sheets. This gates those variants.

## For win

### 29 November — DF-M23 presets ready for review

PR requested — `mixview/presets-chain` at `f73ddc8e15347ab26fcdcdd07926dfb5057a1407`. The chain merges recovered `69f03e2092e0` into main `ad3fcbebd28e`. Land presets first. Gate and De-esser admission follows DF-M11 and ADR-0255 d3 (h).

- The card and Browser share the configured User Library and file list. A Function Preset recalls settings and its displayed name in one Undo. A Channel Mix Set replaces the native functions in one Undo and preserves the placement of surviving devices. The folder policy is in `mix::presetDirectory`.
- Both generations of v1 files load. For the earlier files that omit the outer enabled field, an existing function keeps its enabled state and a newly inserted function starts enabled. An unsupported function or missing live state refuses the whole set before any project edit.
- MSVC x64 Release with warnings as errors passed. All 372 headless suites passed together with FFmpeg available and two physical cores assigned. Two earlier unrestricted runs missed the background-render deadline after Stop. All 28 focused Mix View suites, seven JUCE-configuration suites, six validators and the binary layout check passed. The 18 archived files gave the expected loads and refusals in both configurations (78 headless checks and 1,800 full-provider checks).
- Release `ADI.exe` SHA-256 `0656BA0EEC822BFC18E310B7A92575EABE4075CDFF39E03F08FB2C78901180BB`. Device-card and Browser checks used component tests. Live interaction remains with win.

### 29 November — preset proposal for DF-M23

- Save one file in the configured User Library. Use `Presets/<deviceKey>/<name>.adifunction` for a native function and `Presets/Channel Mix Sets/<name>.adimixset` for a channel. The card shows the preset name and opens a floating list filtered to that device. One button opens the same place in the Browser. The channel offers the equivalent list for sets. Both read the same files.
- Keep the 16 November UTF-8 JSON carrier, format `adi.native-presets`, version 1. Read compatible older v1 files, including files copied from the old location. Missing controls take their restored-state or factory values. Unknown versions, malformed files and unsupported contents fail before any edit or Undo entry.
- A Function Preset holds one native kind's UID, enabled state, normalized values by stable parameter ID and named state blobs (hex), including page settings. Apply it only to the chosen function. A Channel Mix Set holds zero or one entry per native kind and replaces the entire native set in one Undo. Neither scope carries project identities, automation, sidechain routes, ordinary plug-ins or processing history.
- Keep matching functions in place. Remove omitted functions. Insert missing functions in the trailing native run after the last ordinary plug-in, using the default order Gate, EQ, Compressor, De-esser, Clip/Limiter. Existing functions and ordinary plug-ins keep their relative order. Undo restores the previous set and placement.
- Recovered build `69f03e2092e0` implements both scopes, validation, runtime preflight, replacement and undo. Its insertion rule puts EQ first and Limiter last in the trailing run. It saves through a system file chooser, defaulting to the configuration folder's `Presets/MixView`. It lacks the shared User Library listing, card preset name, floating list and Browser button required by ADR-0258 d18 and ADR-0267 d7.

### 29 November 2026 â€” Recovery of the November Mix View branches

Audited 364 local Mix View heads against every fetched remote ref and cross-checked their tips against all 1,864 branches advertised by the remote at the start. 123 local branches reached 431 distinct commits outside that history. Counts below are per branch **before** publication and overlap. Each listed tip is now verified on its identically named remote branch. The branches were published as recorded, in 25 groups of up to five with at least one minute between pushes. All qualifying local branches were published.

#### What users could reach if the recovered work landed

- **DF-M23 â€” presets.** On `mixview/native-presets-20261116` at `69f03e2092e0`, the device menu offers Save/Load Function Preset and the channel menu offers Save/Load Channel Mix Set. The chooser calls the four `ProjectDocument` operations. Loading one function targets that device. Loading a Mix Set replaces the channelâ€™s native set in one Undo step and preserves ordinary plug-ins. The `mix_presets`, `mix_preset_file`, `mix_preset_runtime` and document transaction sources and tests are present. The 16 November review build `5aa82cc6cc09` passed the whole-set live test, including an empty set, Undo/Redo and project reopen. The single-function cases that could be staged passed. Held-gesture and replaced-target-under-chooser cases still need live evidence. The proposed v1 file format and storage decision remains with win.

- **DF-M28 â€” native dynamics.** At the audited main tip `17faaa0ea062`, Clean Compressor already has an available Add entry and a processor factory. On `mixview/gate-usable-20261118` at `82197ba34` and `mixview/integration-analyzers-dynamics-20261118` at `4e5c6dfdf`, the availability check and native factory also connect **Classic Gate** and **Allround Wide De-esser**. Both have mono/stereo audio hosts, an automatable threshold, saved state and internal/routed key paths. `test_mix_gate_host.cpp` covers audio and recall. These are loadable implementations on the recovered branches. Other styles, full control surfaces and a current live acceptance run are separate. The Gate and De-esser hosts were absent from the inspected main tree.

- **Other recovered paths.** `mixview/native-carve-routed-20261119` wires the Carve stage and its controls into the native EQ. The original STACK row-picker, paired-EQ gesture and limiter card/broker histories are preserved as well. Main already has a searchable row-end picker. Archived branch availability is distinct from integration or release acceptance.

#### Stash and recovery refs

The paired-EQ stash `13bb87eb80cd` is functionally superseded and can go after the retention decision. Its six tracked edits were unstaged, with no untracked-file parent. Five resulting files match `909e76107c10` byte for byte. The sixth adds refused-gesture and ownership handling in the later revision on `mixview/stack-paired-eq-20261119`. The original stash object and its index parent are preserved in the recovery bundle. The two other stash entries belong to other seats.

All 34 seat-related recovery refs and the exact stash are in the verified `mixview-rescue.bundle` on a second physical disk. The bundle also contains the 123 original named tips. Bundle SHA-256 `c0540c9b307443a65b6b741f34129e1fb8616c9a57408a08173bfacf6db6571b`. Its prerequisite history is available from main at `17faaa0ea062`. The table classifies source retention separately from exact commit identity. Keep refs, stashes and work folders were left in place.

#### Fourteen detached tips published at the director’s request

Each archive branch points at the original recovery commit. The existing keep ref has the same suffix. The three additional pushes carried five, five and four branches, with the same one-minute interval.

| Published branch | Original tip | What it holds |
|---|---|---|
| `held/mixview-recovery-1129/limiter-adaptive-cold-phase-1120` | `43a40a5123c0` | Compares cold-start limiter output across styles and isolates the Adaptive mismatch by history and callback split. |
| `held/mixview-recovery-1129/mix-dfm34-exact-red-1120` | `834f4016e3aa` | Exercises the older native EQ and Clean compressor adapters against exact output after suspension and wake. |
| `held/mixview-recovery-1129/mix-dynamics-cumulative-proof-1119` | `075024e772bd` | Combines Clean Hold, filtered Clean and Opto work with the device-key preparation refusal, retry and refresh tests. |
| `held/mixview-recovery-1129/mix-export-suspend-red-1119` | `a72668e49057` | Reproduces zero-tail offline suspension and compares ordinary offline quality with the export-quality path. |
| `held/mixview-recovery-1129/mix-limiter-idle-history-proof-1119` | `16ba919dca30` | Checks limiter idle behavior before and after buffered audio, alongside the neutral EQ wake and format-handoff proofs. |
| `held/mixview-recovery-1129/mix-m59-replay-check-1119` | `34e365fdbf45` | Retains staged spectrogram hops and exercises recovery from a full history budget without an idle retry loop. |
| `held/mixview-recovery-1129/mix-m60b-paired-red-1120` | `2620de1e7cda` | Runs pre/post-FX VST3 key samples, default-active bus shape and real routing tests against the older Session preparation path. |
| `held/mixview-recovery-1129/mix-native-tail-red-1119` | `3867998d7675` | Reproduces native EQ and limiter idle tails that persist indefinitely. |
| `held/mixview-recovery-1129/mix-pr651-debug-1119` | `bd1e8f9a1b37` | Combines the historical review stack with shell-fixture diagnostics, including stack use and phase checkpoints. |
| `held/mixview-recovery-1129/mixview-final-review-1120` | `aad803efe2cf` | Combines realtime spectrum maximum, the paired VST3 key work and Shaper finite-input and low-Drive fixes for the 20 November review. |
| `held/mixview-recovery-1129/visu-clear-backlog-view-1120` | `b00652b9e670` | Exercises Clear against unpublished spectrogram work with the source-position fence applied. |
| `held/mixview-recovery-1129/visu-clear-backlog-view-red-1120` | `3e35b012ba39` | Preserves the pre-fix Clear test for an unpublished spectrogram worker backlog. |
| `held/mixview-recovery-1129/visu-group-pressure-spec-1120` | `7e021f9e0ee4` | Exercises grouped spectrogram history under a frozen byte budget and reader revision changes. |
| `held/mixview-recovery-1129/visu-raw-group-dual-frozen-red-1120` | `cb107d05f9a0` | Tests fairness between frozen raw and grouped history readers at capacity and stability of the raw picture. |

#### Remaining recovery refs

Each suffix below is under `refs/keep/1129/`. A carrying archive branch contains the exact original commit. Patch witnesses identify equivalent work when the original commit is outside the published archives.

| Keep suffix | Tip | Disposition |
|---|---|---|
| `focus-fir-forward-bench-1120` | `ef1cd04847a4` | Can go as a duplicate source snapshot. Corresponding patch exists at `0db1d34d5f`. |
| `focus-fir-key-reuse-proof-1119` | `c58d081caabb` | Can go as a duplicate source snapshot. Corresponding patch exists at `858c879f9d`. |
| `focus-match-locate-current-1120` | `876891133635` | Can go as a duplicate source snapshot. Corresponding patch exists at `565ae1589a`. |
| `focus-match-locate-proof-1120` | `0e9964fb6018` | Can go as a duplicate source snapshot. Corresponding patch exists at `565ae1589a`. |
| `focus-mid-projection-proof-1119` | `cf806af2d1dc` | Can go as a duplicate source snapshot. Corresponding patch exists at `780aaff807`. The earlier regression is also preserved at `8aaded6587` on `mixview/focus-mid-extrema-red-20261119`. |
| `limiter-cold-idle-matrix-1119` | `db2ce383ee11` | Carried exactly by `held/mixview-recovery-1129/limiter-adaptive-cold-phase-1120`. |
| `m60-identity-resolver-1120` | `84d9cab8359e` | Can go as a duplicate source snapshot. Corresponding patch exists at `626cdf8e5f`. |
| `mix-dsp-gate-1119` | `78d2f81f4ade` | Can go as a duplicate source snapshot. Corresponding patch exists at `d839d365db`. The witness is on the preserved Carve reduction branch. |
| `mix-focus-one-bar-component-red-1119` | `6bdc4ded1b59` | Can go as a duplicate source snapshot. Corresponding patch exists at `fdf10023ef`. |
| `mix-hold-cumulative-proof-1119` | `98866c54f825` | Carried exactly by `held/mixview-recovery-1129/mix-dynamics-cumulative-proof-1119`. |
| `mix-key-prepare-refusal-red-1119` | `10db7c3deacd` | Can go as a duplicate source snapshot. Corresponding patch exists at `7a400ecd58`. |
| `mix-m60b-paired-proof-1120` | `031bd65c1ca1` | Carried exactly by `held/mixview-recovery-1129/mixview-final-review-1120`. |
| `mix-neutral-eq-graph-proof-1119` | `364d5c707509` | Carried exactly by `held/mixview-recovery-1129/mix-limiter-idle-history-proof-1119`. |
| `mix-neutral-eq-wake-proof-1119` | `06c85f39cc79` | Carried exactly by `held/mixview-recovery-1129/mix-limiter-idle-history-proof-1119`. |
| `visu-clear-default-projection-1120` | `ad2ba25e17b7` | Can go as a duplicate source snapshot. Corresponding patch exists at `b56653a72f`. |
| `visu-group-publish-proof-1120` | `fa2755c67651` | Carried exactly by `held/mixview-recovery-1129/visu-clear-backlog-view-1120`. |
| `visu-group-publish-red-1119` | `b2b9a5b7316c` | Carried exactly by `held/mixview-recovery-1129/visu-clear-backlog-view-1120`. |
| `visu-group-raw-cap-red-1120` | `6c2510f78d4b` | Carried exactly by `held/mixview-recovery-1129/visu-clear-backlog-view-1120`. |
| `wt-r537` | `d28fc6d59d33` | Can go as a duplicate source snapshot. Entire tree matches `ae6cd08326`. |
| `wt-trial-mv` | `07066b915338` | Can go as a duplicate source snapshot. Entire tree matches `23f048ef33`. |

Four recovery refs, `clones-time-native-red-check`, `wt-686-clap`, `wt-686-pub` and `wt-trial-1122`, belong to other seats or a cross-seat rehearsal. They remain for their owners.

<details>
<summary>All preserved branch names, original tips and pre-push counts</summary>

| Branch | Original tip | Commits outside remote history |
|---|---|---:|
| `mixview/add-review-work-20261116` | `89032dab326f` | 4 |
| `mixview/analysers-clean-20261119` | `e5365fb987d7` | 1 |
| `mixview/analyzer-validation-snapshot-20261114` | `4dc3df82235a` | 12 |
| `mixview/appearance-layout-clean-20261119` | `5b6e521db657` | 7 |
| `mixview/appearance-settings-clean-20261119` | `8e91ffadd6db` | 2 |
| `mixview/average-domain-repair-snapshot-20261114` | `ebc790ea402e` | 24 |
| `mixview/browser-tool-search-20261119` | `3c61d8994cbe` | 2 |
| `mixview/bx-meter-click-reset-1119` | `c2dd9c8a148b` | 1 |
| `mixview/carve-authoring-20261118` | `943f72dfdf26` | 53 |
| `mixview/carve-reduction-dfm55-20261119` | `d839d365dbb9` | 5 |
| `mixview/carve-residual-fixture-private-20261119` | `b565fdaa87d4` | 2 |
| `mixview/channel-groups-ci-20261113` | `6920f815b087` | 13 |
| `mixview/classic-after-compare-20261119` | `5875ccebfe5a` | 20 |
| `mixview/classic-scope-20261119` | `3098e15cdc2c` | 2 |
| `mixview/claude-keys-ui-20261117` | `dc5b123b99ca` | 21 |
| `mixview/clean-idle-verification-20261116` | `77ffee3af955` | 4 |
| `mixview/clean-prepare-recovery-1119` | `19c7c832b9d8` | 7 |
| `mixview/compare-clipped-demand-20261119` | `536b957ec737` | 16 |
| `mixview/compare-curve-dfm24-20261119` | `3de14050945b` | 5 |
| `mixview/compare-spectrum-scales-20261119` | `13ca9db67b94` | 14 |
| `mixview/compressor-hold-ci-20261113` | `2c4358b134ab` | 17 |
| `mixview/device-identity-extra-regression-20261119` | `3dbe92739ce0` | 9 |
| `mixview/device-identity-regression-20261119` | `549a83d771ed` | 1 |
| `mixview/device-key-20261116` | `ba9dccedef87` | 16 |
| `mixview/device-key-shape-exact-red-local-1120` | `b92115293729` | 1 |
| `mixview/device-panel-key-1118` | `17824e5728f7` | 31 |
| `mixview/df-m13-work-red-20261122` | `a3a105c12861` | 1 |
| `mixview/df-m60-b-vst3-route-red-20261119` | `9d3e6b7df80e` | 1 |
| `mixview/df-m60-d-width-red-20261119` | `a82c9949b982` | 1 |
| `mixview/dfm24-classic-fixture-1119` | `c4a768ef175c` | 1 |
| `mixview/dfm24-classic-idle-paint-1119` | `78619844938a` | 15 |
| `mixview/dfm60-final-regressions-20261119` | `119de4f2c04d` | 8 |
| `mixview/dfm60-same-journal-receipt-red-private-20261119` | `54c4d07b311e` | 9 |
| `mixview/dfm60-same-reference-identity-fixture-private-20261119` | `455fcb18a817` | 9 |
| `mixview/dfm61-main-meter-transport-20261119` | `bb63e3cc0df5` | 3 |
| `mixview/dfm61-overview-restore-20261119` | `551e14aee443` | 5 |
| `mixview/engine-key-shape-windows-proof-20261119` | `2d0b7cd11f10` | 2 |
| `mixview/engine-review-work-20261116` | `7aa60c14276b` | 19 |
| `mixview/eq-chain-repair-snapshot-20261114` | `fa9474863082` | 14 |
| `mixview/eq-equal-pdc-unread-test-20261119` | `0e2bf152a133` | 1 |
| `mixview/eq-missing-key-20261119` | `90bfcbefad68` | 1 |
| `mixview/eq-pages-worktree-snapshot-20261114` | `a0548d3c062c` | 7 |
| `mixview/eq-serial-repair-snapshot-20261114` | `6fb411a986a9` | 1 |
| `mixview/focus-align-correction-plan-20261119` | `748f780ec60e` | 10 |
| `mixview/focus-align-measure-20261119` | `c923dd692e9b` | 4 |
| `mixview/focus-align-preview-20261119` | `5ad59d97802f` | 6 |
| `mixview/focus-align-proof-20261119` | `5a6b4efd7423` | 15 |
| `mixview/focus-align-request-20261119` | `405665171318` | 11 |
| `mixview/focus-align-tap-window-20261119` | `2e2298dcb423` | 5 |
| `mixview/focus-align-worker-20261119` | `8b2193dab3a3` | 8 |
| `mixview/focus-bar-scope-broker-20261119` | `c6719680d58b` | 7 |
| `mixview/focus-clean-20261119` | `0494fd79978e` | 4 |
| `mixview/focus-flat-scope-paths-20261119` | `d7b9a38cc757` | 2 |
| `mixview/focus-iir-authoring-20261118` | `f3ca265e3724` | 56 |
| `mixview/focus-match-learn-20261119` | `a37c95a94f39` | 2 |
| `mixview/focus-match-response-validation-20261119` | `fc262b0491e4` | 3 |
| `mixview/focus-match-seek-20261119` | `9684e372365f` | 5 |
| `mixview/focus-meter-presentation-1118` | `c76af13bf3ec` | 69 |
| `mixview/focus-mid-extrema-red-20261119` | `dedc37030073` | 3 |
| `mixview/focus-one-bar-test-20261119` | `49c8a065c699` | 1 |
| `mixview/focus-raw-summed-scope-20261119` | `9ec53f56f18a` | 2 |
| `mixview/focus-recover-latency-20261118` | `9e8c3244b7f0` | 88 |
| `mixview/focus-residual-phase-gate-lands-after-2026-12-03` | `65b9751f7f61` | 1 |
| `mixview/focus-scope-bar-bounds-20261119` | `ab83d3ee89e6` | 2 |
| `mixview/focus-scope-bar-projection-20261119` | `8624e6a64b67` | 4 |
| `mixview/focus-scope-overrange-20261119` | `1d9eabc93638` | 2 |
| `mixview/focus-signed-lag-20261119` | `75f59fbe4cc9` | 2 |
| `mixview/focus-worktree-snapshot-20261114` | `ca314cbcb9e2` | 10 |
| `mixview/folded-dot-audit-1118` | `14dc9a0b8bc1` | 79 |
| `mixview/functions-worktree-snapshot-20261114` | `2a73e9e8d219` | 4 |
| `mixview/g-reset-20261114` | `33c641369385` | 20 |
| `mixview/gate-usable-20261118` | `82197ba3480f` | 25 |
| `mixview/info-dock-fixtures-1118` | `d56dfc2bddce` | 57 |
| `mixview/integration-analyzers-dynamics-20261118` | `4e5c6dfdf1bb` | 102 |
| `mixview/key-gap-latency-20261118` | `a6333fd0bd09` | 31 |
| `mixview/keyeq-cut-labels-20261113` | `2ebc3f3ba4af` | 20 |
| `mixview/limiter-bypass-child-fade-1119` | `57aff195851e` | 6 |
| `mixview/limiter-bypass-dfm15-20261119` | `f77edcc650c6` | 6 |
| `mixview/locate-fence-test-20261119` | `18124ca7de2a` | 1 |
| `mixview/main-monitor-audition-clean-20261119` | `e16b665d8f1e` | 4 |
| `mixview/main-monitor-filter-20261119` | `8aab2379aa70` | 5 |
| `mixview/main-output-meter-clean-20261119` | `5cfd5b22fc56` | 3 |
| `mixview/match-locate-exact-red-local-1120` | `8436d15f23e2` | 1 |
| `mixview/meter-analysers-integrate-20261119` | `52705043e61c` | 5 |
| `mixview/monitor-detached-reset-20261118` | `8108cf4366b4` | 76 |
| `mixview/native-carve-observation-20261119` | `60f4ddcd2683` | 10 |
| `mixview/native-carve-routed-20261119` | `3bcd49e54ec6` | 4 |
| `mixview/native-device-identity-20261119` | `e1bdcda0dc9c` | 1 |
| `mixview/native-focus-iir-resume-20261119` | `c5d9db3d57ec` | 9 |
| `mixview/native-focus-iir-routed-20261119` | `e428769800be` | 7 |
| `mixview/native-limiter-broker-20261119` | `1816478d0b8a` | 104 |
| `mixview/native-limiter-card-20261119` | `9fffedfa3baa` | 111 |
| `mixview/native-limiter-reduction-20261119` | `d28c659a6ad8` | 103 |
| `mixview/native-presets-20261116` | `69f03e2092e0` | 4 |
| `mixview/paired-eq-gesture-20261119` | `2df41f89c2ec` | 104 |
| `mixview/persist-reported-latency-20261119` | `16f46d7e7402` | 1 |
| `mixview/pr651-windows-shell-diagnostic-20261119` | `b9d92bb23e74` | 2 |
| `mixview/presentation-tokens-1118` | `41e4837b7a45` | 67 |
| `mixview/preset-verification-20261116` | `5aa82cc6cc09` | 20 |
| `mixview/reconcile-dsp-558-573-20261119` | `958441150f2e` | 9 |
| `mixview/reconcile-dsp-m57-20261119` | `ce8690d0a5e3` | 11 |
| `mixview/review-phase-bands-20261122` | `37ca5f3ee1df` | 2 |
| `mixview/scope-continue-20261118` | `404b92673ecc` | 2 |
| `mixview/sounding-now-clean-20261119` | `43fcef03939e` | 1 |
| `mixview/span-detail-dfm55-1119` | `029fbd124be7` | 10 |
| `mixview/spectrogram-budget-finite-20261118` | `b89b139d5930` | 84 |
| `mixview/spectrogram-column-groups-20261119` | `0e534d566985` | 2 |
| `mixview/spectrum-remaining-looks-20261119` | `e448d6494625` | 13 |
| `mixview/stack-eq-spectrum-20261118` | `f38bd5cf5685` | 99 |
| `mixview/stack-paired-eq-20261119` | `34c7a7aa4382` | 108 |
| `mixview/stack-row-add-chips-1118` | `0e618fd10df4` | 68 |
| `mixview/stereo-meter-20261118` | `8873cf82ad2c` | 1 |
| `mixview/stereo-meter-surface-1118` | `6f6175de2e99` | 7 |
| `mixview/stereo-meter-weighting-20261118` | `dcba44f1cfec` | 97 |
| `mixview/test-tile-release-clock-20261119` | `a3fca66df5ed` | 1 |
| `mixview/theme-main-20261118` | `0cdf08065a7b` | 88 |
| `mixview/visu-sweep-dfm55-1119` | `fb8711d2e6d2` | 11 |
| `mixview/vst3-default-active-fixture-private-20261119` | `0f509ae7128b` | 9 |
| `mixview/width-publication-red-probe-20261119` | `946f03079423` | 4 |
| `mixview/windows-session-20261119` | `4fe8c6652e71` | 3 |
| `mixview/work-compressor-noop-prepare-joined-20261122` | `64cc657cc262` | 1 |
| `mixview/work-owned-portability-ed76-20261122` | `398b060e9da7` | 1 |
| `mixview/work-strict-owned-d870-20261122` | `6db188d5c8f9` | 1 |

</details>

## 25 November 2026 — MX-30 Realtime Average monitored burst · lands after 3 December

- Branch `mixview/mx30-parked-realtime-burst-lands-after-2026-12-03` at `b87b53a82504`, after shared Scope `3167cecd45f2`. The one-second average now reuses the certified quiet prefix that already protects Cumulative Average. A monitored pulse and a following silent block can arrive before one pass without resetting the average or changing the hop grid.
- Two checks failed first. Strict Release passed 5,720 checks in 12 suites. The resumed bins, count and clock match the uninterrupted run exactly. The below-floor nonzero history still ages.
- Cumulative review ZIP SHA-256 `cc33bbb2f3cb0f87b3493947c897333e5352f1db3383884b599b5b0721dcc654`. The retest brief covers all three stopped-monitoring slices. The live checks and timed CPU remain pending.

PR requested.

## 25 November 2026 — before-date cumulative software component gates

- The cumulative `678bfbe1464a` product still uses the strict Release build. An isolated diagnostic build of the existing shell fixture used one unused-local warning exception on its own compilation unit to get past the previously reported Release fixture warning. The product and tracked sources were unchanged.
- The three software-only fixture modes passed 921 Mix View, 350 Arrangement and 8 Appearance checks. The assertion shown at entry is the fixture's intentional watchdog probe.
- The warning remains with the fixture's owner for the canonical strict target. The before-date cumulative review remains requested at its existing head.

## 25 November 2026 — MX-30 Scope with Cumulative Average · lands after 3 December

- Branch `mixview/mx30-parked-scope-average-lands-after-2026-12-03` at `3167cecd45f2`, after the monitored burst fix `7301a65a85fc`. A raw Scope on the same source and profile can share the completed zero window and stay idle alongside Cumulative Average.
- Three checks failed first. Strict Release passed 5,715 checks across 12 suites. One tap, one analysis domain and one plan serve both readers. During a certified ring wrap there are no further worker passes, reads, transforms or publications. A monitored burst resumes both views with the same samples and source position as an uninterrupted run.
- Cumulative review ZIP SHA-256 `6c9c08d76b23ee058222158e965aa7b2e1f94326de485255dd6a5b1c792fc72e`. The retest brief includes the shared-reader case and the preceding independent burst fix. Live and timed CPU remain pending.

PR requested.

## 25 November 2026 · MX-13 Scope vertical zoom · lands after 3 December

- **PR requested** `mixview/mx13-scope-vertical-zoom-lands-after-2026-12-03` at `087992d94353d1382a76633e25b134e5297930fa`. Alt-wheel changes the time-waveform scale in 6 dB steps, up to 24 dB in either direction. Both traces and the stationary cursor use the same scale. The capture interval, Freeze, selected region, and metering stay tied to the original samples.
- Two new component checks failed first. Release passed 1,190 shared-analysis, 558 Mix View and 594 spectrum assertions. The changed editor and its test compiled with warnings treated as errors. No new tap, transform or project edit.
- Review ZIP SHA-256 `a72ae295222eb98ae907c01ba379e352bf65c1393c9ec92692dc55afd9c9241f`. Executable `5d5f1d8ee1ffd9118950edcba4ccac4bb880493f50dd880ed299fec721e7bc57`. Retest brief uses the same source hash.

## 25 November 2026 · MX-13 Scope cursor beat edge · lands after 3 December

- **PR requested** `mixview/mx13-scope-cursor-grid-edge-lands-after-2026-12-03` at `523f1bdba39e2f15a0451cdd3f3ba4891a620779`. At 123 BPM and 48 kHz the first sample of beat 1.3 is 46829. The cursor now uses the same half-open sample interval as capture, including when moving back to the previous beat, and reuses the current beat's label while the pointer remains inside it.
- The component check failed only at the rounded-down edge before the fix. Release passed 1,191 shared-analysis, 564 Mix View and 594 spectrum assertions. The three changed units compiled with warnings treated as errors. No additional audio demand or project edit.
- Review ZIP SHA-256 `d138e171e173771cee3f1579e893aa90d5214e5182cf27cc6cb7282e53ed5237`. Executable `5b06234043321b045aa67ee77feb737cf5e84b4ae301670bdffd16eb71a49ff5`. Retest brief uses the same source hash.

## 25 November 2026 · MX-13 Focus Scope beat and bar grid · lands after 3 December

- **PR requested** `mixview/mx13-scope-musical-grid-lands-after-2026-12-03` at `66f69b6fdfc52bf029b594b2523148617c7dfea0`. Time-domain plots now mark beats and bar starts at their heard sample positions. Changes of tempo and meter shape the spacing. A frozen waveform holds its own grid across tempo edits. Frequency plots use their own axes.
- The grid caches its pixel positions, bounds work in dense projects, and acquires no tap or transform. Release passed 1,193 shared-analysis, 569 Mix View and 594 spectrum assertions. The three changed units compiled with warnings treated as errors.
- Review ZIP SHA-256 `b51aef49e0a40359c169a95ce0325b3448a63d6ce81a461bd01c37d271ce0cdd`. Executable `19f3c20f342a998d274fe58ad75f39b28392ecc2184a50715d05d4696797efd5`. Retest brief uses the same source hash.

## 25 November 2026 · MX-13 Focus Scope vertical pan · lands after 3 December

- **PR requested** `mixview/mx13-scope-vertical-pan-lands-after-2026-12-03` at `39a52b470a8978c73a5cd096aee87b190addc7a5`. Alt+Shift-wheel pans by a quarter of the current half-range. The waveform, zero line and signed level scale move together in each lane. The heard samples, meter results and time grid retain their values, including when frozen.
- The pan test failed before the change. Release passed 1,193 shared-analysis, 572 Mix View and 594 spectrum assertions. Editor and test compiled with warnings treated as errors. Pan and reversal use the existing capture with no extra analyser requests or project edit.
- Review ZIP SHA-256 `91ec30d136176072ad6c6064a2013a49f8a3d68b2c3ff8ddf8816debfb18acfb`. Executable `381a6c241503598f0e0fd0b28faea50db927800ccea353bef578eafd7108dea2`. Retest brief uses the same source hash.

## 25 November 2026 · MX-13 largest signature grid · lands after 3 December

- **PR requested** `mixview/mx13-scope-dense-grid-lands-after-2026-12-03` at `c984222a62033893f5ce91f6a7c24426c086f3b6`. The project format permits signatures with 255 beats. The old grid stopped after 128 intervals. The bounded pass now covers all 255 beats and has room for all 1,020 marks in a four-bar interval.
- Both exact position and bar-start checks failed before the fix. Release passed 1,195 shared-analysis, 572 Mix View and 594 spectrum assertions. Editor and broker test compiled with warnings treated as errors.
- Review ZIP SHA-256 `35ffa1236d434edacacd5ff524d20068af6ea5a62aba381a260d33ea81d40534`. Executable `cc780a2d39c6c7229787579ad0b2dbb85907a60354dac36826673c7e37cff236`. Retest brief uses the same source hash.

## 25 November 2026 · MX-13 Focus Scope seek revisions · lands after 3 December

- **PR requested** `mixview/mx13-scope-seek-fence-lands-after-2026-12-03` at `792cf7e64b50cab90f61f318f0a19adc907951c7`. A pending seek retracts the old live capture across Scope views. After acknowledgement, a grouped request skips old audio at overlapping timeline stamps and can start at the first sample of the new revision, without replacing its taps. Freeze keeps the deliberately held interval.
- Both the stale Overlay picture and the missing first complete beat failed before the fix. The broker test also rejected old overlapping samples and checked the exact new start. Release passed 1,203 shared-analysis, 578 Mix View and 594 spectrum assertions. The four changed units compiled with warnings treated as errors. The portable broker check passed.
- Review ZIP SHA-256 `877028155a003120440adf0075f6aeb742fe3dc423e5c0deb1c0f3718b3d6abd`. Executable `ddd9986d9cc615db3f6b9ca3e14468dea90fb932094da386914b4aef6cf8e0b7`. Retest brief uses the same source hash.

## 25 November 2026 · cumulative strict Release on current main · lands after 3 December

- **PR requested** `mixview/review-nov25-main-lands-after-2026-12-03` at `a21269b42d167525cf78a2792de708b08f30d1bb`. This is the joined review head. It includes main `300efe611`, the scheduled analyser and Scope work through the seek fix, the graph/Limiter/EQ clock stack, DF-M69 and the optional DF-M65 pin. All four merges were clean.
- The Windows x64 Release and requested test targets compiled with compiler warnings treated as errors. Ten headless suites passed 5,347 assertions across graph suspension, Limiter/EQ core and host, the native pipeline document, Focus, shared analysis, Spectrum and Mix View. The Focus suite compared 5,081,550 samples with zero counted callback allocations or deallocations.
- Before-date review order: DF-M69 and the Clip pin stand independently. Land the exact graph hook before the Limiter clock and the Limiter clock before the EQ clock. The after-date preview carries those same commits with main's accepted fixes. The signed-zero exception remains recorded in the EQ clock review.
- Review ZIP SHA-256 `7b427ca8cfef036d1c859fb16784e797dc787e3774dcc70c75ed6f250c510c8f`. Executable `9c8459c118d5a27443b5a067b99fd9e2315d7368e05a1c0019e4569ba151857b`. Scanner `0e6b075de4c902e9bd99a61146b896bbdf631da2114bb6e08624d6c4e4711268`. The cumulative retest brief uses the same source hash.

## 25 November 2026 · MX-13 Scope 1/16 Note · lands after 3 December

- **PR requested** `mixview/mx13-scope-sixteenth-note-lands-after-2026-12-03` at `c8168ec83efd01cd7a6a1dfee98848d9a98aae15`. Focus has a 1/16 Note capture option. It starts at each real bar's grid, clips an irregular bar's final note, and observes a mid-note signature edge. The default is One Bar.
- Strict Windows x64 Release passed 1,206 shared-analysis, 580 Mix View and 594 spectrum assertions. Tests pin exact fractional and short-bar edges, the maximum timeline bound, and the first 6,000 heard samples at 120 BPM on the original two taps.
- Review ZIP SHA-256 `cb15290e386925de797fe3ed64ed46eb3f703a5d8fb8b26ce87461bc424b1a0d`. Executable `a8f2875d560d4d8368c634e69e09150df94e6c680e9b1313235a6966059e502d`. Retest brief uses the same source hash and builds on the cumulative current-main review.

## 25 November 2026 · MX-13 Scope Two Bars and Four Bars · lands after 3 December

- **PR requested** `mixview/mx13-scope-long-windows-lands-after-2026-12-03` at `749f2dc8507aaa846c9d2d5693eae7101604c805`. Two Bars and Four Bars stream the aligned capture. Tempo changes determine the heard sample spacing, and a new signature anchors the next group. The 123 BPM four-bar boundary is sample 374634 at 48 kHz.
- The long-window path uses one grouped reader on the two source taps while filling and releases short preview subscriptions after alignment. The headless four-bar fixture retains the first and last pulses across 384,000 samples. Strict Release passed all ten suites, 5,361 assertions.
- Review ZIP SHA-256 `34573d94bcb00571f2d2c615aece7022af2877c917d0ce65a98d6dea3390cdf2`. Executable `5fee0016883efcb0895f95a2acb8f6402d661d9642e46051605a9f74ba56f758`. Retest brief uses the same source hash.

## 25 November 2026 · MX-13 Focus Scope time zoom and pan · lands after 3 December

- **PR requested** `mixview/mx13-scope-time-viewport-lands-after-2026-12-03` at `d4bedd0fae0fdd4f34a08c5c874aa5bc7ea7ef6b`. Ctrl/Cmd-wheel zooms around the pointer. Shift-wheel or horizontal scroll pans inside the captured envelope. The waveform, beat grid and region projection share an exact visible sample interval. Existing captures and measurements are retained through viewport moves and Freeze.
- Strict Release passed all ten suites, 5,366 assertions. The new gate verifies sample 36,000 at quarter width in a centered 2× viewport, the measured selection through a pan, return to the full capture and unchanged broker work counters.
- The branch includes main `73e26e4aa`, including ADR-0254. The already-requested musical-length work (`c8168ec83`, `749f2dc85)) is evidence for DF-M74 after 3 December. The intake's new work remains parked under its prescribed order.
- Review ZIP SHA-256 `11c610b044f09aa3357ba9dab7b2c92d1b4f44e83f440e37a39d97fa7624bbc3`. Executable `2286dff054cca55197a39e852d0877e54abcd3cd2339a0d893ae9caf5cd8d157`. Retest brief uses the same source hash.

## 25 November 2026 · MX-13 Scope fixed-time windows · lands after 3 December

- **PR requested** `mixview/mx13-scope-fixed-time-lands-after-2026-12-03` at `0964711f471371aaf166f3e3e1c911eefd36f3a6`. The 85, 170 and 340 ms choices use the pre-intake Mix View program. Free Run begins at the heard position after acknowledgement and advances by each completed sample interval. The musical grid inside the capture uses the project's current tempo and meter.
- Strict Release passed all ten suites, 5,378 assertions. Gates cover sample rounding at 44.1 kHz, all three real component choices at 48 kHz, contiguous captures through a tempo/meter edit, and freeze with no broker requests.
- Review ZIP SHA-256 `768425de07c36c123b2579b569919fb8ff435f4814d5988f0054c78aae9c4f35`. Executable `8fa5fd5c3b8a1dc81b47285a8bd340985aa30aac70e3d53d69df3dd683a44392`. Retest brief uses the same source hash.

## 25 November 2026 — Focus Scope holds completed picture on Stop

**PR requested — `mixview/mx13-scope-stop-hold-lands-after-2026-12-03`, `1c6e4747e`, after `0964711f4`. Lands after 3 December.**

- Ordinary Stop dims the last complete two-source Scope picture, leaves its cursor and viewport usable, and releases both preview and grouped readers. Restart or Locate clears the ordinary hold. The dedicated Freeze command retains its existing hold across transport moves.
- A queued Stop survives its pending frame. A different acknowledged Locate invalidates the picture. The software-peer regression reproduced both missing hold and cursor failure before the fix and verified zero new acquisition and analysis while held.
- Strict Release passed all ten suites, 5,384 checks. Archive SHA-256 `0bff79e3980b94bc047ea4cec5d11a7b5aa0f09b4b15d89c19cf1ba785e46f30`.

## 25 November 2026 — MX-21 Spectrogram contrast

**PR requested — `mixview/mx21-spectrogram-gamma-lands-after-2026-12-03`, `5a2384d69`, after `1c6e4747e`. Lands after 3 December.**

- Gamma is a local display choice from 0.50 to 2.00, with 1.00 restoring the original palette exactly. The raster recolours its retained intensity bytes once. Scroll and Sweep export the current palette mapping, and the All tile uses the same choice.
- The component gate failed first on the missing control. The frozen Sweep check proves byte 113 maps to 50 at gamma 2, then returns to the exact neutral pixels. The gaps, raw dBFS cursor, sibling picture and broker counts stay identical.
- Strict Release passed all ten suites, 5,388 checks. Archive SHA-256 `83cd8d5252e985052f0c1ae726962ed807c4ee0e7c49848498de6755d6aefe97`. The separate floating analyser's choice-at-open needs a Window loan.

## 25 November 2026 — MX-13 windows for one remaining Focus channel

**PR requested — `mixview/mx13-scope-one-layer-lands-after-2026-12-03`, `339cf8259`, after `5a2384d69`. Lands after 3 December.**

- The Scope window chooser stays enabled after the Focus group goes down to one. Difference returns to Overlay, then becomes available again when a second member joins. A one-source capture uses the existing heard-time path and reads its own L/R phase.
- The broker and component tests failed first. The completed 85 ms window owns exactly 4,080 samples at 48 kHz, including both pulse edges. One source takes one tap, one grouped reader and zero FFTs. Stop detaches the tap and retains the picture. The missing-pair probe produces no residual FFT.
- Strict Release passed all ten suites, 5,398 checks. Archive SHA-256 `fa7f0b6a379a7224b4d138e77b95f63613837b133dfdd12974f1d89a085408d0`.

## 25 November 2026 — MX-13 independent Scope layer channels

**PR requested — `mixview/mx13-scope-layer-channels-lands-after-2026-12-03`, `832dfcabb`, after `339cf8259`. Lands after 3 December.**

- Each layer can follow the window or choose Stereo, Left, Right, Mid or Side. Grouped Mid and Side use the same heard sample pairs as the existing raw extrema. Sum, Difference and the phase operands keep their prior math. Left or Right can select the stored raw bins immediately.
- The worker allocates folded bins only for the requested lanes when views differ. The uniform projection uses its existing sample loop. The new checks cover two asymmetric displayed folds, one-source Side, a global change during capture, and offset edits from Freeze. Two taps and one grouped reader remain enough for two sources, with zero FFTs.
- Strict Release passed all ten suites, 5,419 checks. Archive SHA-256 `d8e6c6c00fa1580455a61b536819c4c3e5ab2a9253f3709ef6fa42bbc7d69ea5`.
- **Devices loan requested:** a positioned true-peak group observer on the shared meter, so Scope can mark the sample and phase of an overshoot with its existing interpolation and work budget. The maximum readout is already built. Marker placement waits for that seam.

## 25 November 2026 — MX-21 heard-time Spectrogram grid

**PR requested — `mixview/mx21-spectrogram-heard-grid-lands-after-2026-12-03`, `b04acc606`, after `832dfcabb`. Lands after 3 December.**

- The Spectrogram comparison producer can opt in to exact heard-sample hop boundaries. Ordinary history retains its own cadence. Comparison history advances only with advancing audio and starts a fresh grid on a seek, gap or source replacement.
- A generated pre/post pair starts 137 samples apart and first matches at heard sample 256. The gate verifies +6.02 and -6.02 dB, overlapping seek revisions, a replaced tap, and zero additional broker work after release. The ordinary reader still starts at sample 17.
- Strict Release passed all ten suites, 5,430 checks. This is a headless producer slice. The signed comparison pane needs the matched columns and its display treatment.

## 25 November 2026 — MX-21 matched Spectrogram columns

**PR requested — `mixview/mx21-spectrogram-matched-columns-lands-after-2026-12-03`, `1854d60dc`, after `b04acc606`. Lands after 3 December.**

- The producer joins only exact Pre FX and Post FX stamps from the same track and audible transport revision. It checks the FFT, hop and gain calibration, respects the heard horizon, and borrows immutable columns into bounded caller storage.
- Signed post-minus-pre dB is available per valid bin. The probes cover missing stamps and buffers, independent tap sequences, delayed or mismatched revisions, partial future windows, both signs and censored values.
- Strict Release passed 11 suites, 5,576 checks. This slice prepares the comparison data. The paired view's demand and presentation follow.

## 25 November 2026 — MX-21 paired Spectrogram demand and Freeze

**PR requested — `mixview/mx21-spectrogram-comparison-demand-lands-after-2026-12-03`, `767187cd1`, after `1854d60dc`. Lands after 3 December.**

- The paired producer uses the existing visual worker clock. Hiding releases both live leases. Freeze retains the exact heard horizon and drops demand. Thaw requires a fresh window from each source, including when other readers keep older results available.
- A failed source replacement preserves the previously accepted pair and releases temporary demand. The probe verifies both failures, ±6.02 dB, the frozen horizon, hidden no-work and a fresh matched hop after thaw.
- Strict Release passed 11 suites, 5,591 checks. This is the headless lifetime slice. The Spectrogram control and signed history can now use it.

## 25 November 2026 — MX-21 Pre/Post Spectrogram

**PR requested — `mixview/mx21-spectrogram-delta-view-lands-after-2026-12-03`, `4c71e15a1`, after `767187cd1`. Lands after 3 December.**

- The dedicated Spectrogram's Pre/Post switch follows its existing channel selector and shows signed Post FX minus Pre FX at heard time. The first display uses the existing theme's two roles on a fixed ±24 dB scale. Each row uses the strongest measurable bin and the raster rewrites changed columns.
- The software-peer gate verifies both signs, the final-sample horizon fence, Freeze across a seek, zero-area release, and restoration of the ordinary Spectrogram. The signed comparison releases its two taps when frozen, disabled or hidden.
- Strict Release passed 11 suites, 5,603 checks. Archive SHA-256 `3097ecd7ac25da5c054aab66dd98a03c8e7e5e44b068ad3ae6ec1e7c0ff312e9`. The review brief also covers current Scope tools and scheduled live comparisons.

## 25 November 2026 — MX-21 Pre/Post Spectrogram cursor

**PR requested — `mixview/mx21-spectrogram-delta-cursor-lands-after-2026-12-03`, `62e733e14`, after `4c71e15a1`. Lands after 3 December.**

- The cursor reads the frequency bin that coloured the cell, its unclamped signed dB change, and its heard sample. It clears in gaps and retains the captured readings through an explicit Freeze and seek.
- The software-peer tests verify 750 Hz at +6.02 dB and 5,625 Hz at -6.02 dB, both at the correct heard sample, with unchanged worker passes, transforms and frame requests on hover.
- Strict Release passed 11 suites, 5,605 checks. Archive SHA-256 `eb70c281d9818f75c1a9b3a10489cd6ff6aad6bf2978ae383f3bfae735cba1bb`.

## 25 November 2026 · MX-21 Pre/Post Spectrogram PNG · lands after 3 December

- **PR requested** `mixview/mx21-spectrogram-delta-png-lands-after-2026-12-03` at `833d19674703adac7784648f0c546707bea37844`. Export PNG waits for a complete heard pair, copies the signed raster when selected and uses the shared atomic PNG writer. A frozen comparison remains exportable across a seek. Thaw waits for a fresh heard pair.
- The missing Export PNG control failed first. The strict Release passed all 11 suites, 5,609 checks. The chooser and pixel identity across two saved files are in the live brief.
- Review ZIP SHA-256 `4639beb5bdb27f1e87dd6be8f5c1af9c176a21de679ee69da3af45bb73c1aeea`. Executable `926d020439621c761c7526dd830bc75ca053bbed644f51d46c4f73968dfe4425`. Retest brief uses the same source hash.

## 25 November 2026 · MX-21 Pre/Post Spectrogram frequency ruler · lands after 3 December

- **PR requested** `mixview/mx21-spectrogram-delta-ruler-lands-after-2026-12-03` at `170c3f543584a12b147f656d806dea2f919b643a`. The optional Hz ruler uses the same logarithmic viewport as the signed raster. Pointer readings use that viewport and clear in the gutter. The export still writes the original raster.
- The missing control failed first. The checks verified the 1 kHz tick, remapping to an adjacent empty cell and recovery of the frozen reading with no additional broker work. The strict Release passed 11 suites, 5,614 checks.
- Review ZIP SHA-256 `b522940070c518585b9c801d77076520c7846a6891eae6c6ff60ee90fed584b9`. Executable `c0765f0b32b27b6fd80ff1716fb647f4855e245ceaa71b6fe26ef90bf8479f31`. Retest brief uses the same source hash.

## 25 November 2026 · MX-21 Pre/Post Spectrogram frequency scales · lands after 3 December

- **PR requested** `mixview/mx21-spectrogram-delta-scales-lands-after-2026-12-03` at `acd4234bebd2776de593e7d472853af31de4e8bb`. The comparison offers Linear, Log, Mel, Bark and ERB. It defaults to Log and keeps the selected scale in the pane. The raster, ruler, signed cursor and PNG use the same projection.
- The missing selector failed first. All five frozen projections resolved the same 750 Hz boost and 5,625 Hz cut, with constant frame requests, transforms and active tap count. Strict Release passed 11 suites, 5,621 checks.
- Review ZIP SHA-256 `01cb37aef4615623d4d0b6cecaf39caf270edf78e57b79dd683c328995cdf01f`. Executable `500383f5834177c299a6c01c8afae5d96bbe2c3bf9e35554e6a71b6ac3b69793`. Retest brief uses the same source hash.

## 25 November 2026 · needs Window / Win · strict Release shell test

- On current main, the shared test helper `tests/ui_test_hygiene.hpp:76` declares `kind` in a loop whose calls disappear in Release. The warning-as-error blocks the shell fixture, including the Arrangement and Appearance gates. The Debug report loop needs a Debug guard inside the existing platform guard. The Mix View seat is continuing the strict app and independent suites on `mixview/review-cumulative-20261122`.

## 25 November 2026 · before-December cumulative Release on current main

- **PR requested** `mixview/review-cumulative-20261122` at `678bfbe1464a619d00e4fbd35455cdbd9b72aff3`. Current main `73e26e4aa` joined cleanly with DF-M69, the graph/Limiter/EQ clock stack and the optional Clip Input pin. Land the graph hook, Limiter and EQ in that order. The two test-only branches stand independently.
- The app, scanner and 11 headless suites built with warnings as errors. All 4,473 checks passed. The shared Release shell fixture fails on the unrelated warning logged below, so its Arrangement and Appearance gates are with their owner. The neutral Minimum Phase signed-zero exception remains open.
- Review ZIP SHA-256 `3899a89b175bb96a621b58b8c30b7bcf722c28a169746c0a0e144641571d6f16`. Executable `745d3f9f3ec1da10e5d958abada8cb79d7f76009aa8ee28e7448227f6f6addbf`. Retest brief uses the same source hash.

## 25 November 2026 · DF-M69 optimized Focus suite verification

- The complete Focus core and allocation test compiled at `-O3` with warnings as errors, including the mismatched allocation diagnostic. The executable passed all 480 checks, 5,081,550 compared samples and zero counted callback allocations or deallocations. This covers the full affected translation unit on the optimized Windows target. The native Linux and macOS legs remain their usual review gates.

## 25 November 2026 · MX-21 Pre/Post Spectrogram Sweep · lands after 3 December

- **PR requested** `mixview/mx21-spectrogram-delta-sweep-lands-after-2026-12-03` at `baf5f43606f6969752b96563c6507bfd9a262993`. Optional Sweep writes the same heard columns in place. The cursor and PNG use the same rotation. Scroll remains the default.
- The missing Sweep control failed first. The checked paths include the first frozen column, both signed values, empty cells and the previous pass after wrap. Toggling reuses the captured columns. Strict Release passed 11 suites, 5,626 checks.
- Review ZIP SHA-256 `01a139c51bb6c1f778874247f09b2a79c8af172aa5fc2dcd315ed5b7a4c83f8d`. Executable `5ea1c3670276682dc852e9608e1b15929af3e8d6995cbe2ec39a087014fc3e08`. Retest brief uses the same source hash.

## 25 November 2026 · MX-21 retained Compare spectrum paths · lands after 3 December

- **PR requested** `mixview/mx21-compare-retained-paths-lands-after-2026-12-03` at `8cb89d83ed6956b14814fec7ea62e4301bb4fc7e`. Compare retains each calibrated trace and its fill. A keeps updating while Hold B reuses the held path. Scale and bounds changes reproject both paths.
- Six checks exposed repeated paint work before the fix. The updated fixture verifies exact repeated pixels, a single A projection with held B, one projection per side for each scale and correct resize geometry. Strict Release passed 11 suites, 5,633 checks.
- Review ZIP SHA-256 `84cc4360470e57fbaa59ebdbb6e3cfeba3aa70761ca43579bd42fd711b93af14`. Executable `45d03cd989fe53f45a33b132311182af703662147f30442bc48e10de54a41bc3`. Retest brief uses the same source hash.

## 25 November 2026 · MX-21 Spectrum block size · lands after 3 December

- **PR requested** `mixview/mx21-spectrum-block-size-lands-after-2026-12-03` at `a41a259b9a7f910074dcdb1e65ec5584cd045e4e`. Auto keeps the existing spectrum profile. The ADI selector adds 1024 through 16384 in powers of two and applies one size to the primary and pins. Freeze keeps the pictured calibration and Thaw admits the requested size on fresh audio.
- Four visibility and default assertions failed first. The 48 kHz fixture verified matching 2048/512 primary and pin windows on their existing physical taps, then a fresh 4096/1024 Auto picture after Thaw. The strict Release passed 11 suites, 5,642 checks.
- Review ZIP SHA-256 `ae2ebd1234bf92fee7b2187849b390b1220b46ec2789ec83a4f99d0b7594d94f`. Executable `47536b7548734af324266aed14676dc6368a14a3cfaf44f4812f142b2e9d63ce`. Retest brief uses the same source hash.

## 25 November 2026 · MX-21 Spectrum overlap · lands after 3 December

- **PR requested** `mixview/mx21-spectrum-overlap-lands-after-2026-12-03` at `9c08ae51e37cd7e61aaf63a742ebd6448e4cca36`. Spectrum keeps 75% as its existing default and offers 0%, 50% and 90% as explicit choices. The block size and hop form one calibration for the primary and pins. A held picture retains its previous profile until Thaw.
- Four control assertions failed first. The tests then verified fresh, matched 4096/2048 windows at 50%, recovery of 4096/1024 at 75% and reuse of the physical taps. Strict Release passed 11 suites, 5,648 checks.
- Review ZIP SHA-256 `e9ee4f3f2ba7895a36fbf68aacc15aad357d9d18d97b34d8d038981f6b7e3f49`. Executable `c1cec9698d3747386ad2ffa0af4a780917906ef42a97dcf980f1b0adc9773f42`. Retest brief uses the same source hash.

## 25 November 2026 · needs Devices and Engine · MX-21 analysis windows and Enhanced Spectrogram

- Additional window shapes need the shared FFT window and calibration owner. The existing Hann profile remains available. The private fixtures cover bin-centred gain, half-bin loss and window width.
- Enhanced needs its worker publication, cadence and time-row policy agreed across seats. The private proofs check frequency and time signs, the two-transform frequency measurement and the three-transform time measurement. The director's Enhanced choice is parked above.

### 2026-11-25 — MX-30 stopped monitoring across a burst (lands after 3 December)

- Branch `mixview/mx30-parked-burst-fence-lands-after-2026-12-03` at `7301a65a85fc`, after `52bb11779103`. A short monitor pulse and then new silence can arrive before a busy display gets its next pass. Retain the last observed, committed quiet prefix so an expired portion of the ring can be crossed without losing the first unknown sample. Re-read the writer clock there. No worker pass is added during settled silence.
- Red first: the two writes between passes caused a false overrun. Strict Release: 5,708 checks in 12 suites. The burst now matches an uninterrupted run in bins, count, hop, stamp, epoch and overrun status. A real Locate before the burst still starts its own interval. Unproved overwritten samples retain the existing overrun path.
- Sealed Release and retest brief accompany this head. Archive SHA-256 `1ddf098f1cd6987ca0f6eceeb01fb8b879803a430778c4be2231b911c8231850`.

PR requested.

### 2026-11-25 — reviewed ends of the current queue

- Main rechecked at `73e26e4aa2c54`. The two after-date Spectrum requests follow overlap, then smoothing `4b642b9b26a9`, then stopped-silence Cumulative Average `52bb11779103`. The earlier cumulative daily review remains `678bfbe1464a`.
- Portability warning pass covered the two changed analyser units and their owned analysis headers, plus the EQ and Limiter backend units. The Classic Scope naming audit covered Analysers, its mode selector, the accessibility title, the tooltip and the skin title.
- Keep the exact-unity meter boundaries as tested. The latest-window clipped-sample count includes unity. The held Spectrum over counter is strict. A reference measurement at unity is still outstanding.
- The next Spectrum window and positioned true-peak work need the shared DSP paths. Enhanced Spectrogram needs the worker contract and the decision recorded above. The remaining native comparisons and timed budgets are parked. The intake's next wave starts under ADR-0254.

### 2026-11-25 — MX-30 Cumulative Average at stopped silence (lands after 3 December)

- Branch `mixview/mx30-park-cumulative-average-lands-after-2026-12-03` at `52bb11779103`, after Spectrum smoothing `4b642b9b26a9`. Keep a completed zero publication when every active interval is exactly zero and the tap certifies silence. Rebase omitted whole hops and the partial hop before wake, new admission or Reset. Histories that have seen any signal continue to count and update, including below the display floor.
- Red first: seven failures. Strict Release: 5,701 checks across 12 suites. Periodic pumps through a full ring wrap add no worker passes, reads, transforms or publications in the settled case. The first resumed bins, full denominator and cursor match an uninterrupted run. A new or reset reader counts only windows beyond its writer fence.
- Sealed cumulative Release and retest brief accompany `52bb11779103`. Archive SHA-256 `9b3a2d8873abc201392930d54fa50c1e934c22e7d41566572e478d93e5d886e9`. Counted work and sample comparisons are complete for the tested matrix. Timed CPU remains pending.

PR requested.

### 2026-11-25 — MX-21 Spectrum display smoothing (lands after 3 December)

- Branch `mixview/mx21-spectrum-smoothing-lands-after-2026-12-03` at `4b642b9b26a9`, after Spectrum overlap `9c08ae51e37cd`. Dedicated Spectrum gains an Off default and fifteen octave widths. One cached display projection is reused by the primary and pins, including when Freeze keeps their published results. The panel releases its projection on hiding. The choice never adds analysis demand or writes audio settings.
- Red first: four menu/visibility failures. Strict Release: 5,683 checks across 12 suites. The numerical tests compare narrow, blended, broad and upper-edge cases to a direct calculation, and check allocation-free reuse after preparation. Software peers verify both held pin peaks, restoration of the same pixels and the existing transform count.
- Sealed Release review and retest brief accompany `4b642b9b26a9`. Archive SHA-256 `b2440d64c4dd2ad4307c78fc806cc572588a4e242eb2184b5851a66671d50782`. Visible reference calibration, menu mapping and timed CPU remain pending.

PR requested.

### 25 November — MX13 Focus musical windows

**PR requested** `mixview/mx13-musical-window-lands-after-2026-12-03` at `5c88abf073d56cd9e5c99f3aeac3d4cb24a68532`, after captured true peak. Focus Scope offers One Beat and One Bar. The default is still One Bar. A view change clears the former interval and region and requests the new window on the same grouped sources. Tempo and signature edges share exact rounded sample positions. A Locate or selection at a rounded-down boundary starts the new interval. The existing Sum level summary remains readable with the added control.

The missing control failed on the parent. Release passed 1,190 shared analysis, 552 Mix View and 594 spectrum checks. The gates cover denominator beats, a mid-beat signature change, a tempo step, adjacent 123 BPM edges, and switching beat to bar on the same taps without an edit or transform. Changed units and the portability proof passed warnings as errors. Review archive `499bb27b3782d8259437d899d83d09894dd28d561c3c227dd454d322aa85e52f`, application `b0af0ace6b5f524a590ce1cdcb638bbb1d5e2a3f4a512f5a41c57b0df9d9412d`.

### 25 November — MX13 Focus captured true peak

**PR requested** `mixview/mx13-captured-true-peak-lands-after-2026-12-03` at `b272da1cd9084ef5999be8f56aa894db06ebf4cf`, after Difference RMS. Stereo Sum offers an optional capture true peak beside its sample peak. It runs on the existing grouped worker only when requested. Both lanes share a bounded 32,768-phase budget per worker pass. It measures the displayed interval with silence outside the capture, and a held picture keeps its measurement. The queued and acknowledged same-position Locate both clear an unheld reading. Continuous reconstruction across the capture boundaries and positioned phase markers remain separate work.

The absent control failed on the parent. The new Locate checks failed before the visibility fix. Release passed 1,185 shared analysis, 545 Mix View and 594 spectrum checks. Direct convolution covers all eight factors, short and long captures, both half-open edges and chunked input. The broker checks capped catch-up, cancellation, immutable output and no new tap or transform. Changed units and the portability proof passed warnings as errors. Review archive `5d94452a384db001eb4e87d1ade034b70ed80560352232b71a6479bf6d5d92eb`, application `66bf999506f2c8a88c74abcd0f8edb5df9d09b86e3da8d76c3c2ea4626521dfe`.

**Needs Devices:** the common true-peak factor calculation can convert an out-of-range quotient to an integer for tiny positive synthetic rates. Scope guards its calls and pins saturation. The common helper can clamp the quotient before conversion so the other callers get the same guarantee.

### 25 November — MX13 Focus Difference RMS

**PR requested** `mixview/mx13-difference-rms-lands-after-2026-12-03` at `a6b79cad5b99498fdb016139f5222a74cdea2a28`, after the frequency ruler. The waveform's RMS reads the same aligned A minus B samples as its graph before decimation and display clipping. Stereo shows both lanes, Left and Right reuse them, and Mid and Side fold before measuring. Freeze holds the number with its waveform. Pair changes, a pending Locate, and Difference Spectrum clear an obsolete readout.

Six checks failed on the parent. Release passed 924 shared analysis, 536 Mix View and 594 spectrum checks. The existing paths produce identical RMS for equivalent short and grouped captures. Exact null, folded pulses, no extra tap or transform, and Freeze through Stop, Locate, resize and thaw pass. Changed units passed warnings as errors. Review archive `fe4e857f1dfa6843a7360cb9137d2208e29638e414760902068c38a5979b8248`, application `c9a4b9cabfa8a274885cf32eaf3d90043a7e7adf917dd17162d3cc6707907e80`.

### 25 November — MX21 Spectrogram frequency ruler

**PR requested** `mixview/mx21-spectrogram-ruler-lands-after-2026-12-03` at `578e321f2b8f037da3939c893f5a6f32904cb843`, after the display levels. The dedicated Spectrogram has an optional frequency ruler in a left gutter. The ticks use the same frequency map as the history and cursor, including the active Nyquist limit. Turning it off restores the original picture exactly. Compact tiles and exported data images keep their original geometry.

The missing control failed on the parent. Release passed 594 spectrum, 521 Mix View and 920 shared analysis checks. The test pins alignment at 1 kHz in Log and Linear at 32 and 48 kHz, unchanged frozen history and work counts, and exact PNG and compact pixels. Changed units passed warnings as errors. Review archive `798abb238f3c36740321019fab7c220e9a45dc8d73604bc36792c47499f94146`, application `d6a21dad8bfe3e63d879005804095857536af57018bd752e623f82fbdf07fc4c`.

### 25 November — MX21 Spectrogram Floor and Ceiling

**PR requested** `mixview/mx21-spectrogram-levels-lands-after-2026-12-03` at `85813f15dac059ccab549fd9540c2876d9709f3a`, after PNG export. The dedicated Spectrogram changes the color range of the current picture, including frozen and Sweep history. A gap of at least 1 dB keeps the transfer well defined. The defaults are −96/0 dB and reproduce every prior pixel. Raw cursor values and history positions remain exact. The All tile uses the dedicated view's settings, and a separate analyser retains its own range.

The control check failed on the parent. Release passed 574 spectrum, 521 Mix View and 920 shared analysis checks. The new checks cover typed controls, clamps, a decoded PNG, restoring exact default pixels and zero extra work counts. Changed units passed warnings as errors. Review archive `a59ab23619a86d1bea15b52d27b81fb3485d1dfaa2a3b06a7b957919587d6903`, application `0511477a4b770e0b2e279ce9e155e8bc06a09ed06d7741575c90967cacb737aa`.

**Needs Window:** seed the scale and level range when opening a detached Spectrogram from the current view. The newly opened pane can then retain independent values. Same constructor path as the prior scale-only note.

### 25 November — MX21 Spectrogram PNG

**PR requested** `mixview/mx21-spectrogram-png-lands-after-2026-12-03` at `44236030eae0e2b8e2d2f6667a4cd8f3b403d056`, after the spectrogram cursor. The dedicated Spectrogram exports its current 128 × 256 data raster. Scroll and Sweep use their display order, including gaps. Palette, scale and Freeze stay local and an open chooser owns its own picture. The export adds no analysis work. Saving checks the selected destination when the dialog returns, then encodes and publishes the complete file off the message thread.

The missing control failed on the parent. Release passed 563 spectrum, 521 Mix View and 920 shared analysis checks. Changed units passed warnings as errors. Review archive `4aa8fae00fdc5db7bf9fa3d8ce6df35c92ee3544a134ae35a7a70fe5edeaade5`, application `6148acd9b80ba41ee8af3e9df4536f71714f8a3093691ad47c2ecf924a44680b`. The retest covers a real save, cancellation, collision handling and the displayed pixel order.

### 25 November — MX21 spectrogram cursor

**PR requested** `mixview/mx21-spectrogram-cursor-lands-after-2026-12-03` at `d6eff615e8ea68ef0004c408fa618e5e74262994`, after the spectrogram frequency-scale branch. The expanded cursor identifies the displayed row and column on every frequency scale, including rotated Sweep history. It reads the raw cell peak and the published heard sample or stopped capture sequence. Waiting, blank, dropped and cleared pixels carry no cursor value. The compact tile stays passive.

Seven checks failed on the parent. Release passed 550 spectrum, 521 Mix View and 920 shared analyser checks. Changed units passed warnings as errors. Review archive `7380125359a792f8a54954c8c31a51d71c3b08f1765595711d6b963ae5b2d6ff`, application `027bf542b9e5bb3c68dfa921aafee457de49bbb45fe0316e31680658542dfd48`. The live retest brief covers stationary and advancing history, frozen reprojection, every scale, and the cleared and unwritten areas.

### 2026-11-25 — Spectrogram frequency scales (MX-21)

The expanded Spectrogram offers Linear, Log, Mel, Bark and ERB. Row bin edges are calculated once per scale and source format. The default Log pixels match the previous calculation exactly. Reprojecting the held raster preserves its immutable history, Sweep position and local Clear fence, and the All tile follows the selected scale.

The missing-control check failed first. Release passed 538 Spectrum, 521 Mix View and 920 broker checks. At 48 and 32 kHz, each scale moves the tone to its expected row without changing analysis work or a sibling picture. The three changed translation units passed warnings as errors.

Application SHA-256 `552cf1b2cf4cbae8a4e1e57bed54b0ee06c22dbaafdc3562f551c346e9fc86e2`; archive `6f05e00f223b712de762d4bb33551e552f5017adea38f7d3421619e48899a37e`. The retest brief covers all scales, Sweep, Freeze and Clear.

Needs Window — copy the selected frequency scale when opening a new floating analyser through its existing settings-copy path. The two open views keep independently editable settings.

PR requested — `mixview/mx21-spectrogram-frequency-scales-lands-after-2026-12-03` at `a31c571e336572bb695aad862df8b149ea4f74fa`, after Focus Scope Freeze. Lands after 3 December.

### 2026-11-25 — Focus Scope Freeze and fresh resume (MX-13)

Freeze holds the displayed waveform, phase and selected measurement through Stop, Locate and resize. It immediately releases its own short and grouped consumers. Thaw discards the held picture and rejects a sibling's pre-thaw window before it can draw. Changing the channel projection or source, or hiding Focus, clears the hold.

The missing-control check failed first. Release passed 521 Mix View, 513 Spectrum and 920 broker checks. Frozen playback causes no tap reads, requests, publications or worker passes from this Focus view. Capture, freeze and thaw create no project edits. Both changed translation units passed warnings as errors.

Application SHA-256 `4b7dc1f3d9a969252b1ff276358e2e768557b0dc2815ca4c5a4aa9b9b84677ce`; review archive `b5ccf6e129c2b5b99069c6932998a271eb71b665e7249af64ce421f03cb0e2d2`. The retest brief covers the visible waveform and a simultaneously open sibling.

PR requested — `mixview/mx13-focus-scope-freeze-lands-after-2026-12-03` at `8243e08d92b48acac2d036c0721a3b6afadb7f7b`, after the parked Spectrogram hop. Lands after 3 December.

### 2026-11-25 — Spectrogram wake keeps its analysis hop (MX-30)

The Spectrogram held still during a certified silent span but lost the partial hop on the way back. It now advances the analysis phase over that span without manufacturing history columns. A compatible Scope view can attach while quiet and reuse the retained result without an FFT or a raster step. A first Spectrogram can still seed its own history.

Four checks failed initially. Release passed 920 broker, 513 Spectrum and 508 Mix View checks. The 13,233-sample odd gap crosses the tap ring, leaves it idle, and wakes on sample 207 with one real column and bin-for-bin agreement against continuous analysis. Both changed units passed warnings as errors, with an additional portable check of the broker. Application SHA-256 `ddb24e75c27c9e4d44af190a30f04896e5372f71e5c280f7253f9f7c91be2d0f`; archive `bb44bad203578b8209f4748fd96e0d84e311c8599cfc88440a9f6977322b20ac`. The review handoff covers Sweep and Scroll and keeps the native comparison pending.

PR requested — `mixview/mx30-parked-spectrogram-hop-lands-after-2026-12-03` at `7fa1d1cb8b176d4183ed00659c506debed494150`, after Scope region measurement. Lands after 3 December.

### 2026-11-25 — Spectral delay signed-silence diagnostic (DF-M34)

Needs Engine only if sign-bit identity is required across graph sleep. The prepared native EQ keeps the exact 1,024-sample delay and both nonzero markers. At wake, an uninterrupted low-resolution spectral dry ring returns the 793 negative zeros it received during the gap, while the suspended path returns positive zeros. The other 980 checks pass, including the positive-zero control. This is the same numerical silence the graph already treats as quiet. The private failing fixture is available for a shared policy review. A local normalization would change saved exact zeros, and the graph loan covers the skipped frame count.

### 2026-11-25 — Archived spectrogram picture changes (DF-M55)

For the saved Classic fast pulse recording, the 8.4 changed frames per second fall in twelve groups of two or three frames, with pairs recurring on the 500 ms pulse period. At slow speed the full image changes 59.8 times per second, while the area outside the steady tone changes about 2.3 times per second. Freeze changes zero pixels. This separates visible content changes from the unresolved native column and publication cadence. The worksheet and narrower live cell are in private evidence. Grouped history remains parked for the actual column rate.

### 2026-11-25 — Focus Scope region measurement (MX-13)

Drag along the waveform to measure the displayed interval. The readout gives absolute heard samples, endpoint times, duration, reciprocal frequency and its note. The selection stays with the captured interval, clears on a different capture, and cancels a held gesture if the plot geometry or transport revision changes. Stack measurements stay within one lane. Difference Spectrum remains a frequency plot.

Release passed 508 Mix View, 513 Spectrum and 909 broker checks, including real component pointer events, both drag directions, final release without a motion callback, a resize during drag and a same-position Locate. An initial run failed nine new checks before implementation. The changed units passed the optimized warning-as-error gate. No additional tap, analysis work or project edit is authored by the measurement.

Application SHA-256 `409212404c26c02f8eac487d5e02ac249ffbcfdeb08744325fd56b85012da9fb`; review archive `c000061c14ad13b5b851658e45739b7d8f04f0a63274896bf21159e4e811fdd3`. The retest brief is in the review handoff.

PR requested — `mixview/mx13-focus-scope-region-lands-after-2026-12-03` at `756ab68b8a4de2cddd62fc87101e4fe4c3a3bc48`, after expanded Spectrum cursor coordinates. Lands after 3 December.

### 2026-11-25 — Expanded Spectrum cursor coordinates (MX-21)

Wide, Detail and Extended now read the same plot coordinates as their traces and rulers. Device retains its established readout. On a 32 kHz source, Wide ends at 16 kHz and Extended and Device suppress the readout beyond the measured range. Pointer movement opens no taps and schedules no transform or frame request.

Three scale assertions failed first. The Release checks passed 513 Spectrum, 909 broker and 490 Mix View checks. Both changed units compiled with warnings as errors. Application SHA-256 `0a428adb45b788d50a458ea8e5572b23e340758508f761827fef122096e6fc06`; review archive `a94e28c25f0f71479a2597d45916ae225078677c953c4802ca33f2e7958e4493`. The retest brief covers the four scales, resize, Freeze and compact mode.

PR requested — `mixview/mx21-spectrum-cursor-scales-lands-after-2026-12-03` at `cebc5e3c46d7450a23bfe39591864b9d4c0eea3d`, after the Focus bar repair. Lands after 3 December.

### 2026-11-25 — Current-main sound replay (DF-M3, DF-M35)

The registered offline providers at `bd52ccf1c` passed eleven Clip and Limiter cases, six stereo and silent routed-key cases at 44.1/48/96 kHz, and nine Clean Auto Gain on/off pairs. Worst routed sample difference was `5.96e-7` and worst RMS was `8.50e-8`, with exact reported delay. Auto Gain Off was byte-identical. The nine inherited high-frequency EQ deviations reproduced byte-for-byte against the previous ADI outputs, with maximum external-reference error `0.11005` peak and `0.00631` RMS. The six spectral cases still need their comparison timing and level mapping. The private replay report records the tested arrays and hashes. No product audio or CPU timings changed in this replay.

### 2026-11-25 — MX-13 full Focus Scope bars after Locate

**PR requested** `mixview/mx13-full-bar-after-locate-lands-after-2026-12-03` at `e00acfe6d`, after the cursor. Lands after 3 December. When one Scope source waited for a future bar, the worker stopped reading the later sources. Their short tap rings overran before that bar started. The worker now advances every eligible source within its existing read budget. It still publishes only a complete aligned interval.

The broker and Focus component each failed a new check before the repair. Release passed 909 broker, 508 spectrum component and 490 Mix View component checks. The real Focus path reuses the same two taps and recovers a complete two-second bar across a same-position Locate. The shared analysis source passed both optimized warning-as-error checks. The other changed units passed their optimized warning-as-error checks.

Verified Release and retest brief are in the private handoff. SHA-256 archive `657f506ba37a5ceeec58ff0963628dfec61e0a519e88d037011ad3dc63b1af43`, application `cf1169ea10cba3007272698e305d2643ba3246bbab9bf88bf1e894a6bc6101ec`, scanner `93e0002c0f4a08a14d904a57f20eb79b0a3b67ec2163953efb436e9bf34607`.

### 2026-11-25 — MX-13 Focus Scope cursor

**PR requested** `mixview/mx13-focus-scope-cursor-lands-after-2026-12-03` at `672b97bd9`, after expanded Phase. Lands after 3 December. The cursor reads bar and beat, absolute heard sample, milliseconds and the signed waveform axis in dBFS. It uses the displayed interval, including the correct lane in Stack, hides for unaligned traces and Difference spectrum, and rejects a stale waveform after a Locate. Pointer motion requests no additional tap, processing pass or edit.

Release passed all 489 software-component checks and both changed translation units passed the optimized warning-as-error gate. The recovery test used the fresh short waveform after a same-position Locate. A separate diagnostic found that the full-bar capture could stay on the short preview after that seek. Follow-up is queued on the bar producer ahead of more display modes.

Verified Release archive and private retest brief are in the handoff. SHA-256 archive `e71a3a29127f4a396f684c37ccd1639d79283b7c9d7db0f2072cf921b41f76e9`, application `1961d16dbb06aeb33716cf69a70910e30b8efda496bd1fe4ff2f3a07c407eb0c`, scanner `ccccce892dfbe8d421331f8e0e6bcf6c78482427ad2e300776ee1e2b949dce52`.

### 2026-11-25 — MX-21 Width and Pan in expanded Phase

**PR requested** `mixview/mx21-phase-band-spatial-lands-after-2026-12-03` at `5a931f0bc`, on the corrected scheduled review tip `5d86afa90`. Lands after 3 December. The Phase rail offers Correlation, Width and Pan. Width and Pan reuse the same band energies and vector history. Compact Phase keeps Correlation and restores the user's choice when expanded.

The broker passed 907 checks and the software component passed 508. The checks cover sign, empty or one-sided bands, and changed presentation under parked audio. Switching rails keeps the tap, transform and plan, and hiding the view releases its demand. All five changed translation units passed their optimized warning-as-error gate.

Verified Release review and private retest brief are in the handoff. SHA-256 archive `37037cb66b5ab3a71ca053a7015d139cdc058870d97012155a747717752665a0`, application `b91754e044676d16d57388ba85e3182553d88dd4c5c6f35b2dcc9519d39fc3f1`, scanner `ccccce892dfbe8d421331f8e0e6bcf6c78482427ad2e300776ee1e2b949dce52`.

### 2026-11-25 — DF-M65 exact Clip Input control pin

**PR requested** `mixview/df-m65-clip-input-step-pin` at `3ad269c4f`. The test passes Input step 162 through the actual normalized setter, prepared processing settings, and a host parameter event. All 288 optimized Limiter checks passed with warnings as errors. Separate float multiply and add give `0xc0f99998` (−7.799999237 dB). Fused arithmetic gives `0xc0f99999` (−7.799999714 dB). The test expects the separate-rounding result pinned by DF-M65. This is a test-only branch. The other CI architectures still need to run it.

### 2026-11-25 — DF-M68 Spectrum statistics portability

**PR requested** `mixview/mx21-spectrum-crest-lands-after-2026-12-03` at `f93fee581`. The one-line repair is merged through the scheduled stack, with `mixview/review-scope-lands-after-2026-12-03` and the parked Phase branch both at `5d86afa90`. All eight refs advanced together. The pre-fix Release translation reproduced the reported optional-construction error. The origin and review tips both compile with warnings as errors on the affected compiler version. Each ref's source delta is only the same aggregate initialization. The sample peak and clip fields remain populated on the descendant branches.

### 2026-11-25 — EQ and Limiter Release review available

The cumulative Release with both clock fixes is at `d4a705aa9`. The verified archive and live retest brief are in the review handoff. SHA-256 archive `fb8a1eb3a5335cd793805a82d265e7b4a24879b25d1bdd924d3e2ae81c6449eb`, application `4e953a7d48b3969c02b22abc1f678a0db51432c0a9de2f4a2953eb6e9879e025`, scanner `cbdeb2b8fe27409a4f6ea67ec801bf88a17d626d5e48fb7d2a9a581790de35ec`. Review remains requested on `mixview/df-m34-eq-clock`.

### 2026-11-25 — DF-M34 native EQ suspension

**PR requested** `mixview/df-m34-eq-clock` at `d4a705aa9`, after the Limiter and before 3 December. The native EQ advances Zero Phase FIR, lookahead and spectral clocks over settled silent slices. After silence, the real graph emits the same PCM as continuous processing, including when a routed key wakes it ahead of the main signal. The stationary witness leaves unproved or unsettled filter state running.

The fresh test failed both suspension checks on the inherited branch. Release with warnings as errors passed 966 EQ host checks, 143 EQ core checks, 119 serial EQ checks and 748 pipeline checks. The graph fixture proves 9,456 samples of latency at 48 kHz and zero allocation or frees through drain, odd-length sleep and wake. The Release package is building.

### 2026-11-25 — Limiter Release review available

The verified Release archive for `1db80412c` and its live retest brief are in the review handoff. SHA-256 archive `946c159a704364442a56f5495ed59cb856209ef37c30c25e5746c40fcc61c34d`, application `421a48a3ab65d8dca1fc64da95eaf59d2f5db490f3d842cce7acb9558b52585a`, scanner `8f4edfa22f9d4f9f23ab25c7fb9e008eb732a84f93f58c1ce96b596fd3a51dd7`. Review remains requested on `mixview/df-m34-limiter-clock`.

### 2026-11-25 — DF-M34 native Limiter suspension

**PR requested** `mixview/df-m34-limiter-clock` at `1db80412c`, after the graph hook `0deaa3d0e` and before 3 December. The wet path records exact skipped frames and carries the delay and convolution phases across sleep. Pending configuration, offline output, dither, Adaptive, and unproved histories keep processing. Transparent can also sleep once its prior signal histories drain. Dry bypass leaves the wet clock paused.

Release with warnings as errors. The new graph gate went from 119 failures to 748/748, across both native providers and 112 rate/style/quality combinations, plus warm drain, edit wake and offline cases. Six suites passed. The direct engine comparison matched all 336 resumed PCM cases bit for bit. This establishes exact wake and omitted DSP work for those paths. Timed CPU and live checks remain open. The review package is building.

### 25 November — DF-M34 graph suspension hook

An active native processor receives the exact number of frames whenever the graph skips its processing on silence. The hook runs after any suspension entry and leaves the existing tap publication and tail drain order intact. Dry bypass keeps the wet DSP clock parked. The test crosses uneven segments under one physical callback, an unrelated event split, a real wake event and dry bypass.

Four checks failed before dispatch was wired. All 218 graph checks passed in the optimized warning-as-error build on the updated main base. This is the shared prerequisite for the Limiter and EQ changes.

PR requested — `mixview/df-m34-skipped-audio-slices` at `0deaa3d0e368a0b9c599981b6dce6f7eab934eb0`. Engine loan for review. Lands before 3 December.

### 25 November — DF-M69 Focus allocation audit

The Focus suite uses the shared matching allocation and release forms. It counts ordinary, nothrow and aligned allocations in the existing audio and owner scopes. The replacement functions keep a call boundary in the affected optimized build, so the allocation diagnostic sees matched calls.

The reported warning reproduced before the change. The optimized warning-as-error Focus suite then passed 480 checks, with zero callback allocations or releases and 5,081,550 compared samples. The other Release warning-as-error build passed Focus and the shared replacement suite. Linux CI confirmation is queued with verification. This touches only the Focus test.

PR requested — `mixview/df-m69-focus-allocation` at `29e4e6b4f00086709ff2ce20b0e99423fbe6386e`. Lands before 3 December.

### 22 November — MX-30 banded Phase wake

The previous Phase wake proof covered the plain output. The Phase page and its tile request per-band stereo correlation too. That combination now preserves the original hop across certified stopped silence, so the vector and band rail wake together after a tap wrap.

Two assertions failed first on the displayed mode's exact request. All 891 broker checks now pass, including unchanged parked counters, both matching stereo lanes, exact signed band values and a single stereo FFT pair at the first audible hop. All 24 named CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed both changed units and Clang passed the implementation.

Release ZIP SHA-256 `53e005a4663ea929e5b84c84b5c3e4d8ca4501619cebcc72421a491111929762`. EXE SHA-256 `5706ee6108a1dbeaa26052bdf717ad9d5af68dd4f771bef44b28e26295924e23`. The brief covers the expanded Phase view and its tile. Timed CPU and live comparison remain pending.

PR requested — `mixview/mx30-parked-phase-bands-lands-after-2026-12-03` at `5881791263734bb2aa9f46a348ffeb2efedcb05e`, also on the joined scheduled preview. Lands after 3 December.

### 22 November — MX-21 opt-in True Peak in Spectrum

The expanded Spectrum has a TP toggle that starts off. It switches the held peak readout to per-channel ADI dBTP. Sample Clips continues to report samples above full scale. True Peak uses the existing meter on the primary Spectrum worker lease. Its interval starts at the current writer and ends when disabled, compact, hidden or frozen. A frozen picture retains its readings.

The missing measurement failed first at four rates and the software test caught the missing switch. All 887 broker and 471 Mix Functions checks now pass. They cover exact ADI meter results from 44.1 through 192 kHz, irregular writes, intersample overs, retained sample counters, reset, a certified silent tap wrap and unchanged tap and FFT demand. All 24 named CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed five units and Clang passed all three implementations.

Release ZIP SHA-256 `c3995a9d4c18a60ebc395f79e460f3d62b034ce4020c5a69d7bbdff0e596260f`. EXE SHA-256 `c3e1fed96286fc9e5cc696407793859a906b06b772eb662b793d65d2e33839bb`. The brief includes a stereo float fixture with sample peaks below full scale and a left intersample over. The reference's exact interpolation and timed CPU remain for further measurement.

PR requested — `mixview/mx21-spectrum-true-peak-lands-after-2026-12-03` at `ed6f816080b7ba5f13bcbc7435502be930a0788b`, also on the joined scheduled preview. Lands after 3 December.

### 22 November — MX-30 parked Realtime Maximum and Sigma timing

Realtime Maximum and Sigma now preserve their original hop through certified stopped silence once their histories have settled to zero. Existing views hold their picture during the silent interval. An additional Scope or opposite realtime trace can join after the tap wraps. The previously admitted view keeps its clock and the new trace waits for a complete window after its own admission.

Fifteen broker assertions failed first. All 852 checks now pass, including the first audible hop, shared immutable aliases, both admission orders and exact bins against uninterrupted input. The tests show no additional FFT, tap or publication while parked. All 24 named CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed both changed units and Clang passed the implementation.

Release ZIP SHA-256 `df0ddc5852261119008915177f965b703f56b7b859bab81ba086f80672e1ba0a`. EXE SHA-256 `3dbe31d9ba257bf2715565dd6a613e0d62ca77876645853c44c3c575e2d3ae33`. The brief covers same-stamp monitoring and a second reader joining while stopped. Timed CPU and live comparison remain pending.

PR requested — `mixview/mx30-parked-realtime-hop-lands-after-2026-12-03` at `cd2ea32076387dace54b0faaf600a31015b78c6e`, also on the joined scheduled preview. Lands after 3 December.

### 22 November — MX-21 Spectrum statistics Reset

The existing Reset control restarts the expanded view's integrated RMS, max crest, sample peak and clip counts from the tap's current write position. It leaves the previously published raw picture and other readers on the same source. Offsets and work skipped during certified silence are reconciled before a fresh interval starts. The expanded viewer is the sole statistics owner in the current UI. A shared broker interval cannot be cleared by either of two statistics owners.

Five broker and one software component assertions failed first. All 829 broker and 459 Mix Functions checks now pass. Reset allocates nothing, does not request a read or transform and preserves any unread audio for the raw views. The new statistics exclude pre-Reset samples even inside an overlapping window. The stopped-ring test also holds the original wake hop. All 24 named CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed four units and Clang passed the two implementations.

Release ZIP SHA-256 `d3db9dda4187290d423bdf56ed8c25b4b5f6db612b43087db568340dca7fa8d9`. EXE SHA-256 `06bf2178c15f64761d64c5b215418a644be39f5738cfa27828c44f907d70965f`. The brief covers Reset against another visible Spectrum viewer and the stopped monitor case. Reference comparison and timed CPU remain pending.

PR requested — `mixview/mx21-spectrum-statistics-reset-lands-after-2026-12-03` at `c33c2a1b43d51c46fa6f65544300030a5cef0dbe`, also on the joined scheduled preview. Lands after 3 December.

### 22 November — MX-21 held sample peak and clip counts

Expanded pinned Spectrum shows a held sample peak and strict clip count for each channel. Each finite sample contributes once from the active interval's writer position. Magnitudes above full scale count, and exactly full scale does not add a clip. The existing current-window Meters reading retains its own threshold. Both expanded level rows use the existing primary lease and appear together when there is room. The smaller layout keeps Balance and Correlation.

Five broker and twelve software component assertions failed first. All 820 broker and 454 Mix Functions checks now pass, including invalid input, finite extreme peaks, ring wrap, seek, Freeze and hidden demand. The tests confirm the same tap and FFT work. All 24 named CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed four changed units and Clang passed both implementation units.

Release ZIP SHA-256 `f2f01f20dcc8bbc74b8b134dca1c2306e069d27dc829c3e87dd59c25b1f1c84e`. EXE SHA-256 `bcf2b397b14fd29e9f17eee1f49c510912d6fb290b5159551345b87b71b7379b`. The brief includes a verified stereo float WAV with 560 left and 120 right overs. True-peak measurement and timed CPU are separate work.

PR requested — `mixview/mx21-spectrum-sample-statistics-lands-after-2026-12-03` at `437987b379cdf65a40d563db9fe2af136ec4bc6e`, also on the joined scheduled preview. Lands after 3 December.

### 22 November — MX-30 parked Scope, Phase and raw Spectrum timing

A long muted interval can wrap the tap while its visible window is parked. Scope, Phase and raw Spectrum now account for the omitted complete hops and keep the fractional hop, so same-stamp monitoring wakes at the next original boundary. When balance is visible, that first reading includes only the audible part of its new hop while retaining the full two-second denominator.

The same regression failed first in all four output combinations. All 812 broker checks now pass, including a ring wrap, no work while parked, the original hop and exact comparison to the uninterrupted samples, stamps, magnitudes and correlation. All 24 named CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed both changed units and Clang passed the implementation.

Release ZIP SHA-256 `f11c76d0a6cea8d077938cbf8d01bbe3b44ba527c3e9338f01c75b7961b0bfa7`. EXE SHA-256 `8c404da3d5ac6b9f1fe443830e3150354bca8ce2093b3083bfff274451fd983c`. Timed CPU measurement and live comparison remain pending.

PR requested — `mixview/mx30-ordinary-window-hop-phase-lands-after-2026-12-03` at `88452a316c6884ac80adf895e70710c4ea55df18`, also on the joined scheduled preview. Lands after 3 December.

### 22 November — MX-21 Integrated RMS and Max Crest

Expanded pinned Spectrum now shows per-channel unweighted Integrated RMS and Max Crest alongside Balance and Correlation. It counts each sample once from the visible interval's admission. The crest holds the largest ratio of 50 ms RMS to running Integrated RMS after a 125 ms warm-up. The existing primary lease supplies the samples. Compact layout, Freeze and hiding release the level history. A fresh interval waits for new audio while the previous curve can stay visible.

Eight broker and five software component assertions failed first. All 800 broker and 446 Mix Functions checks now pass, including the exact 5.441 dB crest fixture, nonfinite input, no added tap or transform and exact quiet-ring wake. All 24 named CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed all five changed units and Clang passed the three implementation units.

Release ZIP SHA-256 `8f91e3948bcb44ecef68e254e42e7c60742902f7be6dc3b633acdcb345a8fd47`. EXE SHA-256 `45e28f456ed50254933a6f015751fedcf85b6fd9ec8ce8f27cccea72afdef80e`. The retest brief includes sealed 48 kHz stereo fixtures. Native presentation and timed CPU remain for live verification.

PR requested — `mixview/mx21-spectrum-crest-lands-after-2026-12-03` at `9d7559acdcbdb4dfd47e16e10e407bac5ffed7f7`, also on the joined scheduled preview. Lands after 3 December.

### 22 November — MX-21 idle Realtime Average

A Realtime Average holding exact zero can park after publishing a ready result inside certified stopped silence. The shared broker advances the omitted zero hops and their partial-hop phase when input resumes. Scope can join the same domain after a tap wrap and reuse the existing plan and tap. Once the average receives a nonzero window, it keeps processing its decay, including values below the display floor.

The silent-parking and first-resumed-hop assertions failed first. All 785 broker checks now pass, including Scope admission during the parked interval and a continuously read reference for the first audible frame. All 24 named CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed the two changed units, and Clang passed the implementation.

Release ZIP SHA-256 `76cb344ab591e96b49ed3ad214706a41c6da6313c683f31a1723b005a84eb8ac`. EXE SHA-256 `a457213ddff8240574acc4377d6603035c6e3320f09166856ab22bf9262ac695`. The brief covers quiet parking, stopped monitoring, Scope admission, seek and Spectrum title smoke checks. Timed CPU and live comparison remain pending.

PR requested — `mixview/mx21-spectrum-parked-rt-average-lands-after-2026-12-03` at `99e9f5ef6e105e8c3def4c6223bb24e85b44ac69`, also on the joined scheduled preview. Lands after 3 December.

### 22 November — MX-21 idle Spectrum balance with transport stopped

A visible two-second balance now parks after its entire history reaches exact zero inside a certified silent tap range. The retained result stays fixed with no further worker reads or publications. Restarting on the same stopped stamp preserves the complete two-second denominator and hop phase. Advancing playback starts a new interval.

The parked counter test failed first. All 777 broker checks now pass, including a tap wrap, a partial hop at the tail of the certified range, immediate same-stamp monitoring, the exact trailing denominator and the first advancing window. All 24 named CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed both changed units, and Clang passed the implementation.

Release ZIP SHA-256 `e10c0854b62672c9d91e2d56af80a5b5aff736184e208de0321e418113d3162b`. EXE SHA-256 `d74ac86f4c14a91999660fffaa975a5daf6857f948f0b308f9ad410f134a53df`. The corrected joined archive includes the earlier Spectrum title repair. Timed CPU remains deferred.

PR requested — `mixview/mx21-spectrum-parked-balance-lands-after-2026-12-03` at `c444e88f164292d63be109a75b380dadef32be29`, also on the joined scheduled preview. Lands after 3 December.

### 22 November — MX-21 Realtime Sigma and Spectrum title repair

Realtime Sigma shows the standard deviation of each bin's linear magnitude. Its mean and central second moment use the same coefficient, with the updated mean used for the residual. The worker takes the square root at publication. Raw, the primary Sigma trace and pinned Sigma traces use the same FFT and physical tap when the profile matches.

The software render caught an out-of-bounds title lookup in Cumulative Average and Realtime Sigma. Both now paint their component title safely. The cumulative and balance topic branches contain the same tested fix. Use this corrected joined review ZIP in place of the earlier Cumulative Average and two-second balance ZIPs, which can crash when drawing Cumulative Average.

Seven assertions failed first. All 771 broker, 496 Spectrum and 443 Mix Functions checks passed. They cover numerical startup and seek, metadata-only publication, quiet parked and wake behavior, painted pins, and Compare Hold. All 24 named CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed all six changed units. Clang reported no diagnostics in the three implementation units.

Release ZIP SHA-256 `8d3604328f6b08f93920c5c32ab2df9d1de53febb77ffe14e163af8f5afa39b4`. EXE SHA-256 `66e681af7eecde22f4e0be23eed1af51124348f99a44ed0661b84c91f7420088`. The brief covers a settled tone, amplitude steps, source and pin behavior, and Freeze and seek. Live reference comparison and timed CPU remain outstanding.

PR requested — title repair on `mixview/mx21-spectrum-cumulative-average-lands-after-2026-12-03` at `4f353e655132ffe750865892e552f484cae75dc1` and `mixview/mx21-spectrum-two-second-balance-lands-after-2026-12-03` at `31643cb0b3ccc2292d97878a37145979eb99096f`.

PR requested — `mixview/mx21-spectrum-realtime-sigma-lands-after-2026-12-03` at `137caa1f924d234246bd5e0f786840905421aa1d`, also on the joined scheduled preview. Lands after 3 December.

### 22 November — MX-21 two-second pinned Spectrum balance

The expanded Spectrum readout measures left/right RMS balance over the most recent two seconds of the primary source. Correlation still measures the current FFT window. The optional history stores positive power sums for complete hops and the exact partial oldest hop, using the samples already read by the primary lease. Compact, hidden and frozen views release the history. Freeze keeps the current picture and its numbers.

The new calibrated tail check failed first. With the fixture isolated from the other visible readers, all 437 Mix Functions checks passed, including the exact R 3.3 dB boundary at 48 kHz, unchanged -1.00 current correlation, one-hop return to Centre, fresh advancing gap, no extra transform and no history in compact or hidden layout. All 24 named CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed all four changed units, and Clang passed the three implementation units.

Release ZIP SHA-256 `7615132f440e8fe65cbf2ef4ef550d9a0789d90a5c94224c59d7909fe231a31d`. EXE SHA-256 `453b39ffc2906649c55b5684fc85b42721cf68dd1053d35cb3de3467bedcc8e8`. The brief covers balance and correlation on the same source, Freeze, resize, seek and both averaging traces. ADI uses a rectangular two-second history. Native ballistics remain for live comparison. Timed CPU waits for the quiet window.

PR requested — `mixview/mx21-spectrum-two-second-balance-lands-after-2026-12-03` at `061841c3e621fdedabe44de0fc22c6843855c656`, also on the joined scheduled preview. Lands after 3 December.

### 22 November — MX-21 Cumulative Average Spectrum trace

Cumulative Average displays the arithmetic mean of calibrated linear bin magnitudes over the current interval. Spectrum and its pins reuse the current tap and FFT for each source. Each lease keeps its own interval, restarts at its first complete window after Clear, and starts fresh on a source or transport discontinuity. Silent windows count without running an FFT. The separate 1 s Average retains its existing response. These are display changes.

Fourteen broker assertions failed first. All 759 broker, 495 Spectrum and 432 Mix Functions checks passed. The hide test uses an isolated track because a visible reader on Main can still analyse fresh Main audio after Spectrum closes. All 24 named CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed five changed units, and Clang passed the three implementation units.

Release ZIP SHA-256 `b97b1e83cf3001938a43bbacf160f6bb195075f8c7d7a4facd0f9a6ecf11ad11`. EXE SHA-256 `95959448ce1ed29963b9d9873f02c4c98461807fa67dd8aeab4b0b65d8d91421`. The retest brief covers source selection, Clear, Freeze, seek, comparison and pinned tracks. Timed CPU measurement still waits for the quiet window.

PR requested — `mixview/mx21-spectrum-cumulative-average-lands-after-2026-12-03` at `86cf0b45da5bcd81e6f7c69b8201becab81162e9`, also on the joined scheduled preview. Lands after 3 December.

### 22 November — MX-21 pinned Realtime Average

The Spectrum trace menu offers Realtime Average for the primary and pinned tracks. It uses the broker's existing one-second linear-magnitude average and the current prepared-rate Overview FFT profile. Switching between Realtime and Realtime Average retains the view's own taps and plans. The dedicated 1 s Average page keeps its 1,024-point view, and Compare keeps any held reference.

The missing trace choice failed first. All 422 Mix Functions checks now pass. They cover the first-hop coefficient, both plotted averaged peaks, physical tap retention without observer leases, unchanged-frame counters, raw restoration, the dedicated page and Compare Hold. All 24 named CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed all three changed units. Clang reported zero diagnostics in both implementation units.

Release ZIP SHA-256 `11b6218ef2725fbce5dbd4ee9eb7f9879cbf226d2df423bcbd32e60698031b83`. EXE SHA-256 `12ca3cf801fa73a9d0f79289e03220247b95d58fb1b2e99af7bb0edf7b04301e`. The brief covers the timed response, Freeze, seek and held Compare. Timed CPU still waits for the quiet window.

PR requested — `mixview/mx21-pinned-spectrum-realtime-average-lands-after-2026-12-03` at `7e4af735825d175fb62488cf0bbd839f2650050c`, also on the joined scheduled preview. Lands after 3 December.

### 22 November — MX-21 Extended logarithmic display grid

Dense Extended traces use up to 1,024 logarithmic cells. Each occupied cell keeps its strongest displayed bin. Interior empty cells interpolate between measured frequencies and both ends stop at the measured limits. Sparse profiles keep their direct path. The grid is display-only and reused with each view's existing immutable publication.

Two software-peer geometry assertions failed first and all 495 analyser assertions now pass. The targeted cases cover a crowded-bin peak, low-bin interpolation, a partial Nyquist cell, resize round-trip and unchanged broker work. All 24 CTests and the 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed both units and Clang passed the implementation.

ZIP SHA-256 `6b2209a58919a068f2274d5432f92a70833c378631ca2f42f330484dd50d4cde`; EXE SHA-256 `19572e396faa2c02d0ba2e918308af2675297a8557e5f37d67eaf7fb3190c56a`. The Claude brief covers peak visibility, 24 kHz cutoff, Freeze, slope and the companion readouts. Timing still waits for the quiet window.

PR requested — `mixview/mx21-extended-log-grid-lands-after-2026-12-03` at `9b3efbdef01f26ea29bb4d4a9cfbf668b0374f21`, also the joined scheduled preview. Lands after 3 December.


### 22 November — MX-21 retained Wide Spectrum path

Wide now projects its line when a publication, slope or scale changes. Paint and resize use that retained geometry. The Wide ruler still follows a lower Nyquist edge and the primary retains its previous stroke. Freeze holds the raw frame while permitting display tilt.

After correcting the test’s grid-line overlap and comparing the same Frozen title state, exactly the two cache assertions failed first. All 490 analyser assertions now pass, including calibrated Hann shoulders at 32 kHz, lower-Nyquist placement, Frozen tilt and resize, exact flat round-trip and cache release on hide. All 24 CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed both units and Clang passed the implementation.

Review ZIP SHA-256 `c332db466761723fae7ef9546de460ae72da2551072641c7e2b893561c3328a1`; EXE SHA-256 `cc70fa4c379cc40901e3808013662e3dcba6acdb948eeae6d57b8a0f495d2ec0`. The accompanying brief covers Wide calibration, Freeze, slope and visibility. The fixed log-cell projection and timed paint budget are separate gates.

PR requested — `mixview/mx21-wide-spectrum-cache-lands-after-2026-12-03` at `96b95c700e631a30cf0a52ef8c29f642377ed10e`, also on the joined scheduled preview. Lands after 3 December.


### 22 November — MX-21 pinned Spectrum stereo readouts

The wide pinned Realtime Spectrum shows current-window RMS balance and signed left/right correlation from the existing primary publication. Freeze holds those values with the curve. Compact layout gives the height back to the plot. One-sided input names the active side and leaves correlation unavailable. Silence leaves both unavailable. Repeated unchanged frames add no formatting, analysis, plans or tap subscriptions.

Seven software-peer assertions failed first. All 413 Mix Functions checks now pass, including Freeze and resume, compact and expanded layouts, one-sided and quiet frames, hidden demand, and unchanged worker counters. All 24 named CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed both changed translation units and Clang passed the implementation.

Release ZIP SHA-256 `da06dc409d1ec8f66b44b4300c3b78ce2dd135ae18779fefda9d2d757095e431`; EXE SHA-256 `5cb0cb8efb9149598a63b14534fdb0fa96b3750bbb60910022c0a41e6c9e81af`. The brief includes four matched stereo WAVs. The measured two-second balance, filtered correlation, crest hold, true peak and clip statistics remain open.

PR requested — `mixview/mx21-spectrum-statistics-lands-after-2026-12-03` at `ef540f239e54325d8a18886c4cc42a38dbfb9f5b`, also the joined scheduled preview. Lands after 3 December.


### 22 November — MX-21 pinned Spectrum FFT profile

Pinned Realtime Spectrum sizes its shared Hann window from the prepared main tap. It requests the nearest admitted FFT to the 85.3 ms base and uses a quarter-window hop. That is 4,096/1,024 at 48 kHz and 8,192/2,048 at 96 kHz. The ordinary 1,024-point reader and the pinned Overview can share the source tap while keeping their own plans. Toggling off takes the primary back to the ordinary plan. The dated scheduled branch includes main’s #714 documentation correction.

Six profile and rate-rebind assertions failed first. All 401 Mix Functions checks now pass, including the same-panel 96→48 kHz rebind with the project stored at 44.1 kHz, two pin tone peaks, plan identity, the ordinary reader, domain release, no unchanged-frame transformation or publication, and stable Compare Hold B. All 24 CTests and 906 / 329 / 7 shell checks passed. MSVC /W4 /WX passed four units and Clang passed three implementation units.

Review ZIP SHA-256 `d32bbc47bb8fe73b88e6a736265bde16a3fd137bf84ca7d0584228f8ac0ecb58`; EXE SHA-256 `128a78cc64948de719f9f3a9bcf49e3691d68798cfba89eeaab5d6aad5aee230`. The brief includes six 48/96 kHz WAVs. The 1,024-cell display grid, power average, statistical ballistics and timed X19 remain open.

PR requested — `mixview/mx21-overview-spectrum-profile-lands-after-2026-12-03` at `a6ef94c95eeae4d2c89fea383d6d6bd7df6f322a`, also on the joined scheduled preview. Lands after 3 December.


### 22 November — DF-M3 native High Shelf sound comparison

Four previously model-only 48 kHz/256 stereo cases now ran through the registered native EQ at `88bab8b9` with exact physical readback and zero delay on both sides. All are 12 dB/oct static shelves with Dynamics and Spectral off. None passes whole-render or settled 2–3 s strict gates. Settled RMS is 0.001508 at 2.2 kHz / Q 2.5 / −8 dB; 0.003188 at 14 kHz / Q 4 / −6 dB; 0.001021 at 20 kHz / Q .25 / +6 dB; and 0.002976 at 20 kHz / Q 4 / +6 dB. Largest peaks occur in the first 480 samples. The settled failure at 2.2 kHz rules out the graph edge and startup as the sole causes.

Private report SHA-256 `5a19c38a4f055df88725d29869e9a8c55098c6adb6c9af26f4102331e7a0e613`. No sealed High Shelf cases at 44.1/96 kHz were available in this ledger. Evidence only. Reference matching for the native shelf remains open.


### 22 November — joined branch after #714

Main advanced to `73f13028225c55a0e1a9cb1491ff43b706a80066` with one UTF-8 punctuation correction in EQ PROVENANCE.md. The before-date review branch merged it without conflicts. Git reports byte-identical source, build files, fixtures and tests to the gated `c1e7d8973` Release. The corrected Markdown decodes as UTF-8. The existing 24 CTest and 906 / 329 / 7 results still describe those build inputs. This documentation-only merge uses the existing review binary.

PR requested — `mixview/review-cumulative-20261122` now at `e665a9aa0ac45624110f5cf5145934058286875e`.


### 22 November — MX-21 continuously staggered pinned Spectrum

The first lead check assumed the broker would still hold the eligible earlier publication when the primary reached it. With consecutive early frames that assumption failed. Each pin now retains one waiting immutable result. The view can present it when heard and keep the newer waiting frame. The next publish epoch and Freeze drop that waiting result. No extra subscription, analysis or captured sample copy.

Two new software-peer pixel assertions failed first and now pass. The exact Release passed 483 analyser assertions, all 24 named CTests, the 906 / 329 / 7 shell checks, both MSVC /W4 /WX units and the implementation Clang check. ZIP SHA-256 `a2abce9e19f7b78c1e7ca610132a67f54cefcda5c9311c420296340e5e78bffa`, EXE `28196de2effb985fa1d5a8687eebc11b9c15912d8e146c92868f34c2f0bf9951`. The accompanying brief includes the continuous timing case.

PR requested — `mixview/mx21-staggered-spectrum-lands-after-2026-12-03` at `e1dbedf9541e2ac716fb998257dd41d300a97120`, also on the joined scheduled preview. Lands after 3 December.


### 22 November — MX-21 pinned Spectrum follows the primary stamp

An advancing pin must be at or before the primary’s first sample for equal-size windows at the same sample rate and transport revision. If the latest pin is ahead, the view keeps the previous compatible outline. Once the primary reaches it, the existing broker publication can be shown. No new tap, FFT or frame timer.

Two software-peer pixel assertions failed first on a lead of 1,024 samples. The exact Release passed both, the catch-up checks, all 481 analyser component assertions, all 24 named CTests and the 906 / 329 / 7 shell checks. Both updated units passed MSVC /W4 /WX. Clang passed the implementation. Release ZIP SHA-256 `f691b997e00d5bf0ab9b96878a66814a889cf0d551c6786259b97b7cb4be10a6`, EXE `52f480665ada9840afb0a2cff1e273edc58f3d95676da105aa8ff0f5d5e14fec`. The Claude brief covers seek, freeze and source changes.

PR requested — `mixview/mx21-heard-pinned-spectrum-lands-after-2026-12-03` at `d1c965d1984864871fb1b8c9fae750067e8d67e5`, also on the joined scheduled preview. Lands after 3 December.

### 22 November — DF-M3 native EQ spectral motion follow-up

The sealed 48 kHz/256 Low spectral gated-key run looks at a 1 kHz Bell, Q 1, −12 dB range and 50% density. The source declares 3,072 samples and native `88bab8b9` declares 1,024. After aligning by those exact delays, the source at its two 50% controls rises in 38–41 ms and recovers in 423 ms. Native 5 / 50 ms rises in 12 ms and recovers in 110 ms. Native 100 / 500 ms rises in 219 ms and has not reached 90% recovery at 650 ms. Left and right agree and the coherent 1 kHz measurements remain readable. The reference’s percent-to-time mapping is still unknown. The aligned audio differs in both diagnostic settings.

Private motion report SHA-256 `59a1bf50f8ec39b0285eb9bbfc4217e23a5bc7e0f01ffff7525d2d1ba866bf71`. No processing changes or CPU timings. The delay and motion contracts remain open.


### 22 November — DF-M3 native Modern and Guitar Amp sound evidence

The verified Windows Release native bank at `d870661d4cb32ce5b069ba1b985186ad474908ad` replayed two additional sealed reference cases, both within the established whole-render peak/RMS gates.

- Modern Limiter at 44.1 kHz/256, manual 32× with True Peak, +12 dB input and −1 dBTP ceiling, retained the exact 2,931-sample delay. Across 192,784 frames including the tail, peak error was 4.17233e−7 and RMS error 2.60984e−8.
- Guitar Amp Clip at 48 kHz/256, live 2× with 50% Soften, was bit-identical for all 376,096 frames including the tail. Both sides report 31 samples of delay.

Reference start and end settings agree and the native saved-state check accepted the matched values. The private report SHA-256 is `51f72c80399482b915a49df4f2f98d20a99c2bdf3b0119471a447034a780df2d`. This entry adds two specific sound cells. CPU, other styles and export conditions retain their separate gates. Evidence only.


### 22 November — MX-13 full-rate Focus Align preview

The original 4,096-sample path still handles the rates it covered, including its allocation-free measurement. Higher rates use an 80 ms stamped capture with 40 ms of common support, two forward FFTs and one inverse of at most 65,536 points per explicit Measure request. It confirms the reported correlation against the raw samples. Nothing runs in the audio callback. The preview proposes no edit.

The old branch failed five new checks. The exact Release passed 742 broker checks, including +3,703 and −3,703 sample recovery at 192 kHz, −15,223 samples with inverted polarity at 768 kHz, seek refusal and fresh recovery, mixed rates, boundary and repeat-peak rejection, and a quiet match with a large finite outlier outside its window. All 24 named CTests and 906 / 329 / 7 software-peer checks passed. MSVC /W4 /WX passed three translation units and Clang passed both production ones.

ZIP SHA-256 `b738043a0c344ce7a185af37f3467655e95028cad0a91a5b028b8f0cc8db80d1`; EXE SHA-256 `4a9e3ee267ef3e4b3d5eb0e6213e18724579c005fa93f5a05d751c0fd287960c`. The Claude brief includes deterministic 48, 192 and 768 kHz stereo fixture pairs. High-rate hardware support and the FilmCraft reference cases are still open. The existing transport-owner acknowledgement still gates Align Apply.

PR requested — `mixview/mx13-full-rate-align-lands-after-2026-12-03` at `910fbc138e0ab7fbb6e3dc2f31c7c29bc0854341`, also on the joined scheduled preview. Lands after 3 December.


### 22 November — DF-M55 Main Loudness PLR

Main Loudness and its All tile show held dBTP minus integrated LUFS from the same snapshot. PLR is unavailable while either source value is unavailable. Freeze keeps each view’s PLR with that view’s readout. No new service read, interval or audio work.

The three new component assertions failed first and passed in the exact Release (476/476). All 24 named CTests and the 906 / 329 / 7 software-peer shell checks passed. MSVC /W4 /WX passed both units and Clang passed the implementation. The Release ZIP SHA-256 is `7867299b7a2c0c0550c7b4727794b3032791c0be905abe3d04d9125ea0b4f88d` and EXE SHA-256 is `28e1863b1c507e679cb03c5d0ebd9ef25845ddfe89771e0636fc6b19dd9b4710`. The Claude brief covers held, live, empty and compact readouts.

Needs Engine — a canonical Main loudness-range value and heard-time stamps for the momentary and short-term history. The approved Main sheet’s LRA and traces need those readings. The PLR uses the existing independent M/S/I and TP values.

PR requested — `mixview/df-m55-main-plr-lands-after-2026-12-03` at `ad7cd6b84ecf6e627d4670a6d87df2d9808ecdd7`, also on the joined scheduled preview. Lands after 3 December.


### 22 November — MX-21 scheduled pinned Spectrum

PR requested — `mixview/mx21-pinned-spectrum-lands-after-2026-12-03` at `03d3bdaa35aa03a185998f9f566520037b90dc63`, also on `mixview/review-scope-lands-after-2026-12-03`. Lands after 3 December.

- Spectrum can show pinned tracks in Realtime. The primary plus up to 15 committed live pins use one compatible FFT plan per source, an ordered legend and stable track IDs. The ninth and later curves adopt completed frames at up to 15 Hz. The page releases the overlay plans on freeze, hide and incompatible settings while Compare keeps its held B.
- Release gates passed 24/24, including 363 Mix Functions checks and the 473 analyser and 732 broker checks. The software-peer shell passed 906 Mix View, 329 Arrangement and 7 Appearance checks. The red control test failed before implementation. Distinct fixture peaks, the 16-curve cap, rename continuity, the held frame and absence of the two overlay FFT plans on switching to All were checked. Strict MSVC passed four units and Clang passed the three changed implementation units.
- Review ZIP SHA-256 `cf6945ebed08d4e8100e8a0cbadd38cf29852c6dda52c878bd479772a6453195`; EXE SHA-256 `0b6d614b9cea3b276703414b480130cfe12656f504e362c8b274f634873df359`. The retest brief and two deterministic 48 kHz fixtures accompany the build. The V7 4096 display profile, overlay traces and controls, and the timed X19 gate remain open. Live and timed comparisons stay with the existing review process.


### 2026-11-22 — MX-36 browser search folds authored names, lands after 3 December

The normal Mix View search now uses Stack's accent folding for channel and tool names. Matching retains JUCE's case-insensitive comparison. The browser caches folded channel names with the track list and reads the passive tool publication only on its existing query/generation boundary. Display names keep their original spelling.

The fail-first software-peer fixture has one hundred audio channels and Main. Seven searches and their selection or retained-query checks failed before the fix, including the accented track, sharp-s, ligature, and an accented tool on an otherwise differently named channel. All 343 component checks now pass. Renaming or removing devices and renaming tracks update the active query, selecting a result focuses its real track without adding a journal operation, and four unchanged frames make zero extra device-publication reads.

Windows x64 Release passed all 24 named CTests and the 906 / 329 / 7 fake-peer shell checks. Both touched translation units passed MSVC /W4 /WX; Clang displayed zero project diagnostics. Joined preview `37115afc2`, ADI.exe SHA-256 `b7a6fbcba3a3df11d46786323804ee41947d5bfd3df2df117b2d0abb3fa25226`, ZIP SHA-256 `750d7c1f629254f6d1ea0fef69a3d27e01dac06f3e4c12aab7a45b444ed65c1f`. The Claude brief covers search, held queries, group filtering and the Phase regression.

PR requested — `mixview/mx36-folded-browser-search-lands-after-2026-12-03` at `37115afc2`, also the joined after-date preview tip.

### 2026-11-22 — DF-M55 Phase by band, lands after 3 December

All and the full Phase page show 24 ERB correlation bands below the vectorscope. The phase calculation uses the same captured stereo window and tap. Compatible readers share one phase plan. It measures only the newest completed window in a worker pass and uses at most two transforms there. Broadband-only Phase, closed or frozen views and one-sided or silent frames add zero transforms. Unoccupied bands stay unmarked. The 32 kHz check verifies the Nyquist bin's half weight.

A fail-first software paint check reproduced a missing 12 kHz trace when a four-sample draw stride skipped the sine's extrema. Drawing the newest 1,024 contiguous points keeps the earlier paint budget. Changing the Spectrum channel preference preserves the stereo Phase picture and lease.

The joined preview includes the current before-December Focus FIR work reduction. The private brief includes a 48 kHz test signal with two opposing bands, sign reversal, silence and a one-sided segment. Visual comparison stays with Win. Timing results still wait for the quiet window.

Checked 24 CTests, including 732 broker, 473 analyser component, 331 Mix Functions and 478 Focus checks. The fake-peer shell passed 906 / 329 / 7 on Mix View / Arrangement / Appearance. The five touched translation units pass MSVC /W4 /WX and the three production units pass the CI Clang warnings. Review source `5d03be372`, ADI.exe SHA-256 `64a71e04ce7e2eed3f0267e6cf22a238bb8f58cd984f8435cf62da1fff91fb88`, ZIP SHA-256 `e80ec60f7f20050bb6ae46ec275ffecc58edb5f6cccff8c6f41a40a3f3ee091e`.

PR requested — `mixview/phase-bands-lands-after-2026-12-03` at `084138bcc`. Joined preview `mixview/review-scope-lands-after-2026-12-03` at `5d03be372`.

### 2026-11-22 — DF-M3 Low Shelf diagnosis

A separate steady-state fit isolated startup and filter-design differences on two native Low Shelf rows. Independently fitted left and right replayed the held-out sections to 5.32e−10 RMS or better. The two tested native sections are +1.16 dB at 18.5 kHz and +1.40 dB at 35.0 kHz versus their references. Their own initial responses take approximately 45–49 ms to reach their fitted recurrence. Saved reference responses follow their settled recurrence from the start. No native audio changed.

### 2026-11-22 — DF-M3 native Low Shelf comparison, evidence only

All ten sealed 12 dB/oct Low Shelf inputs now ran through the real registered native EQ at its verified `88bab8b9` replay pin, across 44.1, 48, 96 and 192 kHz. All ten have the expected zero latency and retain the exact mapped physical settings. No cell passes the full audio null. The largest early peak error is 0.202. The isolated 2–3 s window also fails all ten, with RMS residuals from 0.000945 to 0.00472, so the start ramp alone cannot explain the difference. The validated reciprocal offline section passed the same inputs. The raw arrays, exact settings and measurements stay private. This evidence does not change the DAW's EQ. The native section fit and current Release retest remain open.



### 2026-11-22 — DF-M13 half-padded Focus FFT, before 3 December

Focus now finishes the first butterfly while packing half-padded input. It skips the padding writes and keeps the same arithmetic, including when a callback yields between the two halves of a pair. At 192 kHz / 512, with ten enabled bands and an independent stereo key, the fail-first gate measured 305,184–305,185 work units per callback. The new ceiling is 304,161. There were zero callback allocations and zero missed deadlines.

Eight old/new renders at 48 and 192 kHz (float and double, internal and independent stereo key) were byte-identical across 1,474,560 sample values. Latency remained 12,288 and 49,152 samples respectively. PCM SHA-256 `cc87ce79372229c01ee0393e885bfdc847b72784801a12c07ec7fbe5c7f0e79`. The 2.667 ms wall-time check still waits for the quiet window.

Release at `c1e7d8973` on the before-December joined branch. All 24 named CTests and 906 / 329 / 7 fake-peer component checks passed. Focus alone passed 478 checks across 5,081,550 compared samples. MSVC `/W4 /WX` passed both changed units, and the CI Clang warning set reported zero project diagnostics. ADI.exe SHA-256 `3061ceab15ed79e98f998305f98993fe20e23de104fc85b4c769f075d2e25db1`, ZIP SHA-256 `17fda6fddd2fd16fd0c2a4108b6db858e56689c53bd66230798012a8572e3bb4`; packaged with the Focus retest brief.

PR requested — `mixview/focus-half-padded-fft-dfm13-20261122`. Joined at the same commit on `mixview/review-cumulative-20261122`.

### 2026-11-22 — DF-M3 serial signed-key check, 44.1 and 96 kHz

Four headless records on sealed `8ba1d810` passed the established peak/RMS gates. With a 256-frame callback, the native Clip → Limiter chain matched the reference latency at 507 samples (44.1 kHz) and 767 (96 kHz). Worst errors were 5.37e−7 peak and 7.62e−8 RMS. Both active and silent stereo keys were tested at each rate. The fixtures use 2× Smooth and Transparent with limiter oversampling and true peak off. Clipper Soften follows the measured cells (50% at 44.1, 0% at 96). This adds evidence for those exact settings. Live checks and the timed comparison remain open.

### 2026-11-22 — #558 CI retry resolved

The unchanged repair tip `3c767304` is green. The Ubuntu ARM64 GCC rerun passed, as did the gate and the other applicable checks. Ready for Win's landing order.

PR requested — existing #558.

## 2026-11-22 — MX-36, reuse Stack parameter demand storage
- Stack reuses its previous device-ID buffer across unchanged layouts. It keeps the sorted demand comparison and restores spare storage before notifying. Fold and unfold each deliver one demand change.
- The measured part of four warm headless frames allocated four temporary ID buffers before the fix and zero after it. The same card and parameter demand remain active. The exact Release passes 331 function checks, 99 real device document checks, all 24 named CTests and the 906/329/7 component checks. Both units passed MSVC /W4 /WX and the production unit passed Clang.
- Needs Devices — `DeviceChainStrip` builds a separate temporary demand vector. Stack's change stays in its own paths.
- Scheduled ADI.exe SHA-256 `cafac9d76546804198f38cb7e8a5d19150c8acce52f8e618d14ea3f0668d305c`. ZIP SHA-256 `e5f917ff6bacb211c62b2a9d4143687f612ce702229437a08d8d5bdcb94ee322`. The same private Focus and Spectrum live checks apply.
- PR requested — `mixview/mx36-stack-demand-lands-after-2026-12-03` at `d9c18ca6`, also the scheduled preview head. Lands after 3 December.

## 2026-11-22 — MX-13, real Device Output stamps through the analyser broker
- Extended the native limiter document fixture with Scope requests for Device Input and Device Output and a Device Spectrum lease. With both native providers and real graph compensation, the output picture shares the Spectrum result, retains the physical tap's waveform and stamp, and matches non-silent compensated input at the same heard sample. Releasing the analyser demand leaves the independent direct observers attached.
- The targeted suite passes 99 checks, the exact test unit passes MSVC /W4 /WX, and all 24 named CTests and the 906/329/7 components pass. This adds a headless test to the existing product behavior. The scheduled app release remains `6c13c217`.
- #558's failed ARM64 dependency-fetch job alone was requeued. Attempt two is running on the same `3c767304a9` head.
- PR requested — `mixview/mx13-device-tap-stamps-lands-after-2026-12-03` at `e0f7030c`, after the scheduled preview and DEV-22 lease. Lands after 3 December.

## 2026-11-22 — Focus Align preview under equal signal and noise power
- The existing integer-lag preview keeps the .70 floor for short or ordinary cases. The narrow extension to .68 requires at least 2,048 common samples and a .15 lead over every other local peak. The chosen lag, signed correlation, transport fences and one-off worker scheduling stay in the existing preview.
- The red 0 dB SNR fixture refused a distinct correct +137-sample peak. The exact Release passes it, the also-passing noise seed, the −20 to +10 dB gain sweep, and the short-window and dual-echo refusals. The broker suite passes 717 checks and the exact app passes all 24 selected CTests and the 906/329/7 component checks. Three MSVC /W4 /WX units and both Clang production units pass.
- Needs reference corpus — the original FilmCraft fixtures at the PLAN pin are still needed for the source-corpus comparison. Current evidence is an independent synthetic check of ADI's preview. The existing Apply and transport-owner dependencies remain recorded.
- ADI.exe SHA-256 `90085fa36eeb7c58db14d812160a0fd07d05af401dd49fa1dfcb6b889ac43874`. ZIP SHA-256 `b6bd4d6216b68751e0a44783b4394ec959962ed6cddabc913097960123395f67`. The private live brief includes exact WAVs and retains the Device Spectrum cursor checks.
- PR requested — `mixview/focus-align-noise-lands-after-2026-12-03` at `6c13c217`. Scheduled preview points at the same commit. Lands after 3 December.

## 2026-11-22 — Reference sound evidence and a CI dependency failure
- DF-M3 Low Shelf. The same frozen 12 dB/oct minimum-phase model passed six additional sealed 44.1, 96 and 192 kHz renders, for ten seals in total. The extension's worst residual was `1.77e-7` peak and `2.82e-8` RMS across complete stereo startup and tail. The tested range includes a shelf centre above the 44.1 kHz Nyquist limit. The private receipt identifies the configurations and hashes. Other slopes, automation and full native EQ parity remain open.
- Needs win — #558's ARM64 job stopped in dependency fetch before compiling, reporting the nlohmann/json pin mismatch after the clone attempt. The branch changes only the matched-filter registration and component relative to main. Windows /W4 /WX and all 43 filter checks passed. The GitHub workflow is still in progress, so a focused rerun is pending.

## 2026-11-22 — MX-30, closing an idle mixer strip
- When the last Strip observer leaves a compatible raw Spectrum domain, its separate Strip picture is released and the raw view keeps its existing publication. Closing the strip no longer schedules an idle worker pass or rewrites that raw view. Pending work for other consumers and the new 50 ms boundary on reopen still run.
- The red suite failed the retained-publication and no-extra-work checks. The exact Release passes 712 broker checks, 24 named CTests and the 906 Mix View, 329 Arrangement and 7 Appearance component gates. Both changed units passed MSVC /W4 /WX and the production source passed the Clang warning sweep. These are work counters. The timed budget and full Mixer canvas remain in their assigned lanes.
- PR requested — `mixview/mx30-strip-idle-lands-after-2026-12-03` at `8e03d995`, stacked on the scheduled preview and strip producer. Lands after 3 December.

## 2026-11-22 — Device Spectrum cursor
- The full Device Spectrum shows the hovered frequency, pitch and level coordinate in ADI's theme. The ruler and frequencies past the source's Nyquist stay clear. A pointer already in the plot reads when fresh audio arrives. The compact Info preview still forwards its click to its parent.
- The red fixture failed the pointer guide check. The exact Release passed 468 Spectrum component checks, all 24 named CTests and the 906 Mix View, 329 Arrangement and 7 Appearance component gates. Pointer use retains the same immutable picture and leaves analysis counters unchanged. Both changed translation units passed MSVC /W4 /WX, and Clang reported zero diagnostics for the production unit.
- ADI.exe SHA-256 `ef065a684d12094d64ddd8e2acbed225ac10432355e59d5649b550b50f7e15f0`. ZIP SHA-256 `40490cb87387f1dd72e469e4adaffb22bc0b55d6c4f95cf8cea8b1ec408db985`. The scheduled review brief leads with the cursor and its live comparison.
- PR requested — `mixview/df-m55-spectrum-cursor-lands-after-2026-12-03` at `e4db4580`. The scheduled review branch points at the same commit. Lands after 3 December.

## 2026-11-22 — Matched-filter review branch reconciled
- #558 merged main `87ea349c69` at `3c767304a9`. Resolved its only conflict in the CMake registration. Main's EQ, serial EQ and compressor registrations are retained alongside the standalone matched-filter target and test. The filter and its test match the prior reviewed source.
- Configured the full headless CMake tree with MSVC warnings as errors. The matched-filter target and test both compiled with /W4 /WX. All 43 checks passed with zero process allocations or deallocations. This is an unexposed component, so the current Windows review builds cover the user-visible work.
- PR requested — #558, `mixview/matched-filters-20261113`, exact head `3c767304a9`. Win's new-head review and CI are pending; keep the dependent first-session items held as recorded.

## 2026-11-22 — Scheduled preview after Win's #710 landing
- Pushed `972567ab33` on the after-3-December preview. It carries Win's exact landed device interface and both cold-export fixes. Focus Scope, Spectrum layouts, the Info preview and shared analyser producers remain available for scheduled review.
- Windows x64 Release passed 24 named CTests (706 broker, 454 Spectrum component and 327 Mix Function component checks) and the 906 Mix View, 329 Arrangement and 7 Appearance software-peer checks. Live pictures and timing remain pending with win.
- ADI.exe SHA-256 `c51ce11d8a3677d506ec390171aa511916e9c873921939aadae50462fa9de06c`. ZIP SHA-256 `b8a1082ab48a7ec9fb28e6d6b7a6913cc8c7836bd8a12601eec20b67a3415f62`.
- PR requested — `mixview/review-scope-lands-after-2026-12-03`, exact head `972567ab33`; lands after 3 December.

## 2026-11-22 — Native EQ sound verification, Low Shelf
- DF-M3 offline evidence. A frozen 12 dB/oct minimum-phase Low Shelf model passed all four independent 48 kHz / 256 captures and the complete stereo startup/tail comparison. The peak and RMS gates were (10^{-6}) and (10^{-7}). The private note records the exact settings, renders and hashes. Rates and slopes outside that set, automation and the product's native EQ response remain open. This check made no product DSP changes.

## 2026-11-22 — Cumulative Release after Win's #710 landing
- Merged main `87ea349c69` into `mixview/review-cumulative-20261122` and pushed `73e7b9a8dd`. Kept Main's exact device interface and vtable order when resolving the single merge conflict. The Clip/Limiter and EQ cold-export fixes remain in the joined review build.
- Windows x64 Release passed 24 named CTests and the 906 Mix View, 329 Arrangement and 7 Appearance software-peer checks. Headless only. The live brief covers cold export, the linked Main meter and Spectrogram Clear.
- Review build ADI.exe SHA-256 `02e2b47afb4fd77dc06dfe17dad96986d00e0b3c5964c99d49c4343e116a9076`. ZIP SHA-256 `db9613ca11efd1fd736eacdfb97a4675d20169da17817b9c36eace5c024c5b4a`.
- PR requested — `mixview/review-cumulative-20261122`, exact head `73e7b9a8dd`.

## 2026-11-22 — Mix View Info follows the Spectrum layout

- **PR requested — `mixview/df-m55-info-spectrum-scale-lands-after-2026-12-03` `ffeebdcb`; lands after 3 December.** The Mix View channel browser's Info spectrum uses the layout chosen in Analysers. Its local Spectrum/Spectrogram choice, selected source and analysis lease are independent. This resolves the earlier Info owner note in the Mix View's own files. The Arrangement Info is a separate work item.
- The unmodified Release failed exactly the Info layout assertion through a real fake-peer frame. The corrected build passed all 327 function checks, including an unchanged spectrum publication and plan. All 24 CTests and headless shell suites (906/329/7) passed. Both touched translation units compiled on MSVC with /W4 /WX and zero warnings, and the production unit passed the CI Clang warning group.
- **PR requested — scheduled cumulative preview.** `mixview/review-scope-lands-after-2026-12-03` now points to `ffeebdcb`. ZIP SHA-256 `c0d286826a00e145d56bd76bcdd979027d9c8d9b5a3fc6fc8a85af374fbe1910`; ADI.exe `7b0442f758f553d34f417f23bc032327b1ca08b342aef529cc3670394717ebc2`. The private brief includes the All, Compare and actual channel-browser Info checks. Live checks remain with win.

## 2026-11-22 — Spectrum layouts in All and Compare

- **PR requested — `mixview/df-m55-spectrum-layouts-lands-after-2026-12-03` `0619d04f`; lands after 3 December.** The All tile follows the Spectrum layout. Compare fills Detail and Extended in its own scale without resetting either source or Hold B, and uses lines for Wide and Device. The pre-fix suite failed the All layout and the two fill checks. The exact Release passed all 454 spectrum component checks, all 24 CTests and the 906/329/7 headless shell checks. Both production units parsed under the CI warning group with zero warnings. The Info consumer remains in Needs Window.
- **PR requested — updated scheduled cumulative preview.** `mixview/review-scope-lands-after-2026-12-03` now points to `0619d04f`. ZIP SHA-256 `c2c6f6fdb23524137df4f27322e3e9d8bff1a78351620ab23f5896a48908e619`; ADI.exe `6c72eb943e0a5173f6d3215735fd56deffad2da9ee99337ff6bec301d96eb665`. The private retest brief includes the exact all-layout and Hold B sequence. The before-date Release remains `cafd7fde`.

## 2026-11-22 — Spectrum presentation boundary and sound follow-up

- **Needs Window — DF-M55 Info scale.** The dedicated Spectrum pane exposes all three reference-based layouts through Detail, Extended and Device. All and Compare are the seat's surfaces. In the existing Info fan-out in `src/juce/ui_shell.cpp`, copy the detail view's scale when its spectrum is eligible, alongside its existing source and slope. Keep the hover handoff, compact plot and hidden-demand gate. The detached analyser already copies the selected scale when opened.
- **Upcoming merge — `f030a59f`.** The preflight against Win's landing head found one conflict, the placement of `canProcessOnWorker` in `device_model.hpp`. Both headers contain the same four interface members; retain the exact Win header when main advances, including its virtual method order. No change is needed on Win's pending branch. The five scheduled-file warnings under LLVM match Win's original fixes. Both cold-export adapters and the EQ backend parsed cleanly.
- **DF-M3 — further offline evidence.** The 12 dB/oct ordinary High Shelf model passed all seven sealed stereo cases. Ordinary Bell results near Nyquist show a conditioning problem beyond host parameter quantisation. A separate reference pilot held 48 kHz Low spectral audio byte-identical across three Attack/Release settings. The corrected spectral mask still differs from the registered native EQ. The private index has the exact gates and motion readings. Product EQ audio remains as authored.

## 2026-11-22 — Native sound checks for external keys

- **DF-M3 — Clip → Limiter with external key passed.** Exact scheduled Release `8ba1d810`, 48 kHz / 256, 400,128 stereo frames per control. Both the active signed stereo key and the silent key held 527 samples of declared delay throughout and passed the full-array peak/RMS gates. Omitting the upstream Clip delay on the reference key broke the comparison by more than three orders of magnitude. The private fixture and hashes are sealed. This verifies the registered processor boundary. The durable export-history handoff remains open.
- **DF-M3 — Ordinary and spectral EQ gaps isolated.** The independent ordinary-Bell model passes 25 of 29 saved and prospective static cases. Extreme Q and the exact Nyquist boundary remain open. The spectral replay now maps the threshold behavior verified by the threshold sweep. The six fixed routed-key cases still disagree on delay and mask shoulders after respecting each processor's declared delay. Diagnostic motion settings do not explain the gap. The matching and failed cells stay private. No product audio or CPU timing changed.

## 2026-11-22 — Scheduled Windows Release for review

- **PR requested — `mixview/review-scope-lands-after-2026-12-03` `8ba1d810`; lands after 3 December.** Supersedes the `2e8896e7` preview. It brings both cold-export fixes into the Focus Scope preview and adds the strip audio-isolation gate and Device Spectrum producer. All 24 CTests passed, including 706 shared-analysis and 325 Mix View function component checks. The three headless shell suites passed 906 Mix View, 329 Arrangement and 7 appearance checks.
- ZIP SHA-256 `37289ee1f3de9a776fd4be57e3706eaf3bf08040d9527365c3bdd8f6b077a63d`; ADI.exe `1bc7b11bea484405db2d1993ac76efc547a5b88b0d09f60b2ae2dea9c9e707c0`. The brief and release manifest have the scanner and source hashes. The separate before-date review remains `cafd7fde`. Live checks stay with win.

## 2026-11-22 — Cumulative Windows Release for review

- **PR requested — `mixview/review-cumulative-20261122` `cafd7fde`.** Windows x64 Release from current main `ac07be74`, with cold Clip/Limiter and EQ delay handling and the neutral-EQ saved-state compatibility fix. All 24 CTests passed, including 940 EQ host checks, 89 pipeline-document checks and 430 generic export-queue checks. The headless shell suites passed 906 Mix View, 329 Arrangement and 7 appearance checks. ZIP SHA-256 `c8ad2fa561b55a401fa6ed75f196c84b0995a904376137649af69c53df3cb0c6`; ADI.exe `25ae550cdd05f4812620c4127deb2d6df7e1d44e89c352c6c81c4474226ba769`. Release and retest brief are together in the private delivery workspace.
- Win's separate macOS shell rerun passed at `b4cc808b`. The comparison of live Clip history across the application export handoff remains in Needs Window and Engine-Win. Time-based CPU and live verification stay with win under the recorded timing and desktop constraints.

## 2026-11-22 — Native EQ cold export

- **PR requested — `mixview/eq-initial-export-latency-20261122` `cafd7fde`.** A real registered EQ added through DeviceHost now publishes its first offline delay as prepared graph state. The regression test failed exactly the two false-report checks for 5 ms Lookahead and Zero Phase plus Lookahead on the unmodified host. All 940 host checks passed with the fix under /WX. The 240-sample audio delay and compensated PDC remain exact; a later actual delay edit still reports once and the next callback adopts the new graph latency. The before-date cumulative branch includes both native cold-export fixes.

## 2026-11-22 — Clip export history measured at the WAV boundary

- **Cold export verified — `5702daa8`.** In the real WAV queue, the untouched project and both controls each used to raise one Limiter latency report on the stopped tick and write zero frames. With the adapter fix they raise none, keep the same graph and declared delay, and write all 48,000 stereo frames. The durable history check below is independent of startup admission.
- **Needs Window and Engine-Win — Clip export continuation.** Playing Smooth then switching to Tube leaves a continuation in the live native bank. Exporting the unchanged project gives a WAV bit-identical to an explicit fresh-history control and audibly different from the retained-history control. The private reproduction includes the three exports and exact state/readback evidence. Keep the knob edit as one Undo and keep the audio callback free of store operations. Capture the bounded native continuation on the message thread at Export. Pin it to the admitted journal/device identity, restore it into the fresh export instance before processing, and preserve committed parameter values and the saved-state fallback. Window owns the capture from the open document. Engine-Win owns the job and snapshot fence if the overlay travels with it. Mix View owns the native export handoff when the calling contract is agreed.

## 2026-11-22 — Cold WAV export

- **PR requested — `mixview/cold-limiter-export-20261122` `5702daa8`.** Clip/Limiter's first offline prepare supplies the correct delay before graph compensation is built without reporting it as a running change. Subsequent owner/audio changes still notify the coalescer. The old implementation failed both cold DeviceHost cases; the exact native pipeline gate now passes 89 checks. A real cold export of 48,000 stereo frames from the untouched project completed. The guard against changes after graph admission remains in force. The comparison of live Clip mode history against committed-state export is a separate test.

## 2026-11-22 — Neutral EQ state compatibility

- **PR requested — `mixview/neutral-eq-fused-default-20261122` `a5e173c2`.** The native host fixture stores the exact fused float just above 100% and reloads it without altering its bytes, then checks float/double pass-through, live suspension and wake on a real gain edit. The unmodified Release failed the two added suspension assertions. The narrow zero-tail proof accepts only that additional representation and passes all 923 checks under /WX. Neither the authored/default parameter values nor the EQ audio calculation change. Win's `b4cc808b` separately prevents fused arithmetic when new host defaults are initialized. This compatibility fix covers older saved values and works independently of that compiler setting.

## 2026-11-22 — Parked Spectrum gate and new release blockers

- **PR requested — `mixview/dev22-spectrum-lands-after-2026-12-03` `57f628c7`.** The updated private broker gate passed 686 checks under /WX. It now verifies a visible device Spectrum settles on certified parked silence even after its ring rolls over, then resumes with an average from the first three new windows. Submitted monitoring buffers still use the regular content path.
- **#710 macOS shell gate — fixing on our branch.** The six neutral-EQ host assertions fail together. The default Gain Scale round trip rounds to the float adjacent to 100 under fused multiply-add, and the current zero-tail proof rejects that representation. Preserve the authored settings and DSP. Add a deterministic check with that exact representation and keep the wake tests.
- **DF-M3 export path — fixing the first failure.** The real fresh WAV render can abort before its first audio block when Clip/Limiter's prepared latency is counted as an in-progress device change. Its graph already contains the correct compensation. Keep the export time guard and fix the native adapter's cold initial publication. Run the durable continuation comparison after WAV output is admitted. The authored playback and sealed Clip/Limiter sample comparisons remain valid.

## 2026-11-22 — Focus Scope Release, CLAP key gate and portability

- **PR requested — `mixview/review-scope-lands-after-2026-12-03` `2e8896e7`, with `mixview/focus-scope-delta-spectrum-lands-after-2026-12-03` `3b057fe9`.** The combined Release includes preview offsets/polarity, phase bars, on-demand Difference spectrum and the MX-12 broker. The component gate first caught a Stereo → Right waveform change waiting for recapture. The waveform now reuses its two stored lanes; the Spectrum request still uses the selected channel. The repaired Release passed 21 CTests, including 325 Mix View function component checks, and all three shell suites (906/329/7). ZIP SHA-256 `d8bd6c87e6380b7ef975616a89fa7809ff8ef5bd843eb6422411bc400114c410`; ADI.exe `accbdf19c563bef76f163189322ab90a5bf7c9cca3bd0a634f9f990390ad15bf`. The separate live brief accompanies its archive.
- **DF-M46 CLAP key — offline gate passed.** The normal document route calls and CLAP host carried a stereo key through an actual processor. A strong pre-FX key ducked the programme and a post-FX key attenuated before analysis left it unchanged. Undo, Redo, disconnect and stored pre-FX route after reopening passed. The fixture sets the processor's key mode through its parameter API. The specific saved route, audio and binary identities remain private; win retains the live editor check.
- **Strict sweep — review addressed on the landing branch.** All 38 Mix View translation units parsed. The nine owned warnings were the exact broker, Focus and picker hunks win already fixed in `bc64511e`. The checked files were clean after those hunks. `9ef376ef` matches the isolated portability topic on all four owned files, including the publication-slot fix in `a66bf15e`. The preserved before-date core with those contents passed 621 broker checks under /WX. The other diagnostics were MSVC-only flag handling in the local clang command line. No duplicate landing is needed.
- **Win live briefs — DF-M53/55.** The private reference continuation now has paired capture sheets for VISU, the three spectrum views, Compare, Classic Scope and the Main meter. It gives exact signal settings, reference frames and open calibration/cadence questions. The captures stay private and run only when the director is idle.
- **DF-M3 sound follow-up.** The simultaneous Clip → Limiter and a saved four-band live → export → live transition both passed strict audio and exact latency at the native backend boundary. The application export queue's durable history handoff is being tested separately. Native EQ's cold parameter ramp also exists in the shipping ADI-Q. The private coefficient study reproduces a measured high-Bell subset and keeps lower ratios, other shapes and quality open.

## 2026-11-22 — Device Spectrum broker and Analysis table dependencies

- **PR requested — `mixview/dev22-spectrum-lands-after-2026-12-03` `86db2eaa`; lands after 3 December.** The broker exposes a visible device-output lease with Block, channel, arithmetic magnitude average across completed blocks and independently resettable raw peak hold. Equal average profiles share an immutable result and the underlying calibrated FFT; closing the last lease removes the tap and subsequent worker work. The two translation units compiled with warnings as errors and the exact Release broker gate passed 683 checks. Devices owns the canvas. Add live checks for reference L+R projection, averaging weights, Refresh cadence and whether Max follows raw or averaged bins. The producer currently uses stereo power and raw maximum.
- **Needs Devices — DF-M55 Analysis table.** Per-channel Momentary needs a BS.1770-only profile in the canonical loudness core. Its current paused mode still runs the true-peak interpolator and allocates the integrated/range histograms per lane. For the named masker, expose a spread-once/score-many ERB API so a visible matrix avoids repeated allocations and full spreading per pair; preserve the current single-pair API. Mix View owns visible-row leases, heard-time matching, stable naming and the table. Keep the row open until those reusable kernels and a hidden-work gate are available.
- **Needs win — current landing window.** The Win portability tip `a66bf15e` still reports the same additive `device_model.hpp` merge conflict with the after-date joined tree. The prior resolved hunk is in `b5faec7c` (`canProcessOnWorker`, bypass transition methods and `didSuspend` all retained). Keep the Win-owned landing patch; reconcile our cumulative after main advances.

## 2026-11-22 — Strip analysis audio isolation and native bank checks

- **PR requested — `mixview/mx30-strip-audio-lands-after-2026-12-03` `74cd68d2`; lands after 3 December with the strip producer.** The added broker test runs two real Sessions through graph callbacks, including 37 samples of compensation at 48 kHz, a seek and a restart to 96 kHz with 74 samples. A visible strip or its retirement leaves both float and double output bit-identical. Physical tap stamps follow the new transport and the retired endpoint stops copying. The test compiled with warnings as errors and the private broker suite passed 688 checks against the exact Release archive. The timed worker and callback budgets remain open.
- **DF-M3 Clip and Limiter — fixed-bank subset passes.** Native registered provider, 48 kHz/256, across six sealed programme renders: three clip modes and three limiter mode/True Peak settings all meet strict sample and exact latency gates. Smooth and Tube are bit-identical. Detailed residuals are in the private evidence only. This covers one bank enabled at a time. Serial Clip → Limiter, multiband, automation, export and external key remain separate. The numerical fixtures and runner hashes stay with the private artifacts.

## 2026-11-22 — Follow-up Windows Release and strip producer

- **PR requested — `mixview/review-cumulative-20261122` `ed76e96e`.** Based on current main `ac07be74`. This Release adds the external-key FIR scheduling reduction, preserves Clean through identical graph preparation, and publishes the native compressor's status transitions. All 21 targeted CTests and headless UI suites (906 Mix View, 329 Arrangement and 7 appearance checks) passed. The Focus fixture checked 5,081,550 samples with zero callback allocations or frees. Release archive SHA-256 `846e9870c2df949eb14f72c1381f498ff9248ea6ec72f687bd44a94db775bf36`; ADI executable `976603bd451c533c763d21c63ba3a648f9cfbe4dbb31ec6b8eb1ec1a19ab810b`; scanner `fc2bb8ebe5db2de8e8832ac7e8823a3c2c0b86c489fee9948972035f3739898a`. The hashes and the retest brief are together in the private delivery workspace. Live verification stays with win.
- **PR requested — `mixview/mx12-strip-producer-lands-after-2026-12-03` `430c7311`; lands after 3 December.** A visible strip requests 96 spectrum points every 50 ms, 300 ms display smoothing and 64 stereo min/max columns from a shared post-fader tap. Matching regular spectrum subscriptions reuse their completed FFT. Releasing the last visible demand releases the tap and schedules no more strip work. Both changed translation units compiled with warnings as errors. The broker passed 668 checks, including the 16+1 frame budget for 17 visible strips at high rate. The window lane owns the Mixer consumer and presentation.
- **DF-M3 EQ — open.** The native host/serial checks pass, including bit-exact wrapper-to-core playback. Nine offline high-frequency reference comparisons still fail the strict null; fitting the saved settled data identifies a coefficient-design difference. Preserve existing audio until the actual reference section is identified and independently validated. The comparison fixtures and measurements stay in the private research workspace.

## 2026-11-22 — DF-M60(d) publication gate and after-3-December Scope branches

**PR requested.** `mixview/df-m60d-panel-publication-20261122` at `ed76e96e` adds deterministic coverage for the companion processing-status publication carried by the width fix. Status alone publishes a new snapshot, repeated status keeps it, and recovery clears it without disturbing the held snapshot or key width. Removing the status from the comparator failed exactly two new assertions. The actual Release comparator passed all 36 checks and no hidden parameter reads.

**PR requested, lands after 3 December.** `mixview/focus-scope-preview-lands-after-2026-12-03` at `ac054b10` adds selected-layer polarity, positive and negative sample offsets, coarse/fine steps and milliseconds readout. Both short and grouped-bar projections adjust aligned samples before combining them. Edges outside the captured interval contribute zero. Broker 631 checks passed.

**PR requested, lands after 3 December.** `mixview/focus-scope-phase-lands-after-2026-12-03` at `7531cc42` follows the preview slice. Layers and Stack compare the first two Mid signals. Overlay and Sum read the signed sum's left/right correlation. Difference does not demand phase. Broker 635 checks passed.

**PR requested, lands after 3 December.** `mixview/focus-scope-delta-spectrum-lands-after-2026-12-03` at `f6b5137a` follows phase. The optional difference spectrum transforms the latest aligned raw window in the grouped bar. Identical operands yield an empty spectrum without an FFT. It retains the existing taps and worker. Broker 649 checks passed. All three slices compiled their changed UI and broker units with /WX. The matching full UI Release gate remains separate from these broker checks.

## 2026-11-22 — DF-M35 and DF-M3, native Clean audio verification

The exact cumulative Release at `88bab8b9` passed nine saved A/B pairs through the ordinary native compressor loader. All 18 output arrays matched the direct-core replays byte for byte across 4,049,152 stereo frames. The measured programme residual stayed below 2.99e-8 peak and 1.31e-9 RMS. The playback replay includes recorded automation events, retargets, reset/wake and reprepare. The test matched the reported zero latency.

The audio and exact hashes are in the private comparison receipt. Win owns the listening check. Native EQ, Clip, Limiter and their serial reference comparisons remain in the DF-M3 queue.

## 2026-11-22 — DF-M36, keep Clean active during a graph rebuild

**PR requested.** `mixview/df-m36-compressor-noop-20261122` at `8b861a32` from current main. Same-format preparation returns before taking the reactivation hold. A private detail accessor lets the regression exercise the real gate without adding work to the audio path.

The software graph test retains the native compressor in both the live and replacement graphs. Reversing the two production lines fails exactly the expected wet-segment assertion. The fixed cumulative Release gate passed 110 checks with zero callback allocations or frees. The same test body compiled with /W4 /WX from the standalone main-based branch. Win's built-in host needs its own gate review.

## 2026-11-22 — DF-M17, high-rate dynamics output verification

The four reviewed dynamics components passed all 20 reducing comparisons at 48, 176.4, 192, 384 and 768 kHz. Each matched the reported zero latency and stayed below the existing peak and RMS limits without gain fit, time shift or trimming. The worst peak residual was 4.48e-8; request and segment variations were byte-identical where exercised. The 768 kHz headless probe first reproduced all four 48 kHz control arrays byte for byte.

The exact DS, Gate and compressor review heads are already published. This item adds private evidence only and is ready for win's register update. It covers four specified settings, with a reducing signal at each rate. CPU, other quality modes and native product admission remain separate.

## 2026-11-22 — DF-M34 owner boundary and completed Stack coverage

**Needs Engine for DF-M34.** Graph already sends the exact frame count to `Node::silenceTaps` each time it omits a callback. The device backend receives only a one-time `didSuspend`. Request one device hook forwarding each skipped segment's exact length. Limiter's 128-sample convolution and audio-delay phases, and EQ's zero-phase FIR and spectral overlap/hop phases, depend on it. Resetting at wake or estimating from callback index would change future audio after an odd-length sleep. The neutral EQ and Clean suspension slice remains the independent completed part. Stateful sleep stays open and current audio behaviour is preserved.

DF-M51 and DF-M52 are present in the joined branch. The picker test covers existing-function disabled state, device/catalogue ordering and dismissal. The fake-peer Stack test opens the plug-in editor from one chip click without an edit and keeps Mix View on close. The Sounding now tests prove the selected set remains fixed as signals and layout change, and that Refresh resamples it. These gates were among the previously published Release checks. No duplicate product slice is needed.

**Needs win for DF-M36:** the `builtin_host.cpp` part is in win's path. The Mix View compressor's deterministic gate proof is being prepared in the owned host and test.

## 2026-11-22 — DF-M13, external-key Focus FIR

**PR requested.** `mixview/focus-fir-external-dfm13-20261122` at `c3f0abb0`, after `fe18068e`. Packing writes directly into bit-reversed FFT slots, and inverse normalization runs while unpacking the samples. The red test exceeded 306,000 work units. The Release now passes all 455 checks. At 192 kHz / 512 and ten nodes with a distinct stereo key, the worst callback fell from 348,196 to 305,185 counted work units (12.35%). Eight float/double, one/ten-node, internal/external-key comparisons were byte-identical across 3,145,728 samples. Latency stayed 49,152 samples, with no missed deadlines and no callback allocations or frees.

The changed limiter and Focus units passed the same strict clang diagnostics as the landing sweep. A planted signedness warning was caught in both a source file and an included header. The remaining callback wall-time gate is tracked under FOR THE DIRECTOR.

## 2026-11-22 — DF-M62, limiter transform portability

**PR requested.** `mixview/df-m62-float-transform-20261122` at `d22b81c1`. The float FFT permutation uses the same explicit unsigned count as the double FFT, so the `std::bit_width` return type on libstdc++ 12 cannot produce signed/unsigned comparison diagnostics. Windows x64 Release passed 1,093 limiter-chain checks and the shared limiter owner suite. Eight standalone round trips passed under MSVC /W4 /WX across SIMD and scalar builds.

**Needs Gemini:** run the existing full-tree GCC 12.2 `-DADI_WERROR=ON` gate on this commit. That compiler gate is still open. Win's strict-warning corrections are already on its Mix View landing branch, so the follow-up sweep targets changes outside that validated tree.

## 2026-11-22 — Review audit and decision guide (DF-M2)

The posted findings on #548, #560, #561, #566, #570 and #573 have fixes on their reviewed heads. The dependent CompleteRequests proof is in #572. The joined branch includes DF-M61's follow-ups to #674. No inline findings were open in the checked PRs. #573's hosted rerun and dependency landing remain with win.

**PR requested.** `mixview/review-cumulative-20261122` at `f2139e29` incorporates the documentation-only main update through `9f2abf4a`. The previously built Release has the same compiled sources. It passed all 19 scoped CTests again, plus 906 Mix View, 329 Arrangement and 7 Appearance software-peer checks. The later #677 engine landing is tracked separately.

DF-M2's private decision guide now records the options and recommendations above. WTS-01 has no acceptance step assigned to this seat in the 20 November table.

## 2026-11-22 — Focus Scope Difference, Left, Right and Side

**PR requested.** `mixview/focus-scope-difference-20261122` at `d850105e`, after the Scope and Align slices in the joined review. Difference shows the starred Main minus the selected recipient from aligned raw samples. A sign fault triggered both null assertions. The Release passed 615 broker, 453 Spectrum and 301 function-component checks. The layout gate still exercises Overlay, Layers, Stack and Sum with Difference present.

**PR requested.** `mixview/focus-scope-channels-20261122` at `950709f9`, after Difference. Left and Right select existing lanes. Side folds the signed samples before binning and shares Mid's optional storage. The selector is panel-wide. Neither selector creates a new tap or FFT. A Side sign fault triggered four projection assertions. The clean Release passed all 19 selected CTests, including 621 broker and 308 function-component checks. The shell component subsets passed 906 Mix View, 329 Arrangement and 7 Appearance checks.

The latest cumulative Windows x64 Release is `950709f9f020fe0528f89320474a67d182fcaa1d` on main `0ea10b8e`. `mixview/review-cumulative-20261122` points to this tip. The latest ZIP is `ADI-MixView-Cumulative-1122-950709f9f0-win64-Release.zip` with brief `ADI-Q-MixView-Cumulative-1122-950709f9-CLAUDE-RETEST.txt`. Verified archive SHA-256 `de2016eadd5ee3b18384eb5d74da58f652746160756827350d8ca375be1ee4cc`, ADI.exe `377d44fce74d4c5deb10d23798c7fec86e1facaa29cd55c8b7e94ab28145d24c`, scanner `fd699cc00d01ad6b01ed81af6f8025b266e94766897a461d038c0563dbdebc85` and source archive `2eb7b6d916f7456236b736b976b4fc69877c670b9572a0c1f53cf20369974511`. The brief covers the approved identity and Locate fixes, analyzer modes and the remaining matched timing retest. Win owns live checks when the director is idle.

Align Apply, Hear Removed and native Carve/Focus exposure still need the owner hooks described in the reconciliation entry. Matched callback timing and calibration of the remaining analyzer reference looks are pending.


## 2026-11-22 — Cumulative Windows Release for Win

The exact x64 Release at `80eacfe89c83a064e7fec26cc0c0ffc972b4218b` builds against main `0ea10b8e`. Nineteen CTests passed, including 605 broker, 453 Spectrum, 291 function-component, 129 document identity, 114 owned VST3 and 463 Focus checks. The three component-only shell modes passed 906 Mix View, 329 Arrangement and 7 Appearance checks.

**PR requested.** `mixview/cumulative-20261122` at `05fedb1d`, successor to the 20 November cumulative stack. ADR-0251 keeps the Classic Scope artwork and ADI name. This preserves main's shared catalogue, Export and automation behavior.

**PR requested.** `mixview/device-identity-dfm60a-20261122` at `6febf651`, after `05fedb1d`. Paste, Duplicate and Browser insert respect the retained device ID floor and exact identity on Undo. Window and Engine review their loans.

**PR requested.** `mixview/focus-match-locate-20261122` at `2aec0323`, after identity. Same-position Locate waits for the applied revision and two new aligned windows. Record remains independent. Window reviews the command-drain loan.

**PR requested.** `mixview/device-key-shape-dfm60b-20261122` at `b418df8f`, separate child of Focus Locate. Engine's VST3 effective key shape is already in main. The owned fixture verifies dormant stereo key activation and the real signal difference between Pre FX and Post FX.

**PR requested.** `mixview/neutral-eq-suspension-dfm34-20261122` at `d8194c80`, independent of the key-shape child. Take this before the already requested FIR reuse slice. The keys, prepared host and offline gates passed.

**PR requested.** `mixview/spectrogram-clear-writer-20261122` at `18281178`, then `mixview/spectrum-realtime-maximum-20261122` at `9d8c214d`. The writer fence stays local and maximum uses the shared spectrum.

**PR requested.** `mixview/focus-scope-trace-20261122` at `6bbe3a26` then `mixview/focus-scope-mid-20261122` at `4af8219b`. Stereo defaults to Overlay. Mid averages the sample pair before finding extrema and has no new tap.

**PR requested.** `mixview/spectrum-cumulative-maximum-current-20261122` at `3e1f7d31`, after Scope Mid. Held bins are local to the observer, Reset uses the writer fence, parked silence preserves the sibling's result and unchanged peaks retain their immutable picture.

**PR requested.** `mixview/focus-align-measure-20261122` at `6637f2ae`. It can land after Cumulative Maximum. One explicit Measure uses existing aligned taps and shows timing and correlation without editing audio or the project. Apply still needs the owner witness recorded below.

`mixview/review-cumulative-20261122` joins the above, the key child and the tested lazy Focus storage change. Use the individual branches for review and the joined branch for reproduction. The local brief is `ADI-Q-MixView-Cumulative-1122-80eacfe8-CLAUDE-RETEST.txt`. ZIP SHA-256 `8e3e7b90186ac2f7de55d313bdd992c508d6f616a3f5da6c9f946a6ba430a89e`. ADI.exe SHA-256 `a82c64ad9600eb77a84e4961941df01efefe2b80bb4eea2f3b16d7d06b57198f`. Scanner SHA-256 `33bdb42de0b816ce5e0bc8ad8405be3ffaf87dd44c5a17d312d5fc48388cf1bc`. The archive test passed. Win owns live testing when the director is idle.


## 2026-11-22 — Focus FIR reuse and dormant transform storage

**PR requested.** `mixview/focus-fir-work-dfm13-20261122` at `fe18068e`, after the neutral Clean/EQ slice `d8194c80`. The optimized internal key reuses forward and inverse transforms only when the current and previous partitions permit it. Separate overlap rings retain the tails of an earlier external key. The tests-only baseline failed four work-limit assertions. The optimized Windows x64 Release passed 446 checks and compared 4,819,406 samples, with zero callback allocations or deallocations. At 192 kHz / 512 for one and ten nodes, internal-key total and worst-callback convolution work stayed below 70% of the corresponding external-key case, with exact paired audio and no missed deadlines. These counters measure work units. Real callback CPU timing remains with the matched quiet-machine run.

**PR requested.** `mixview/focus-lazy-storage-20261122` at `80eacfe8`, after the joined review ancestry `bc118bae`. Keep this as a separate two-commit core review. Preparing native IIR without phase allocates no transform storage. The first FIR or phase configuration allocates it on the owner before latency admission. The red baseline failed two storage assertions; the optimized Windows x64 Release passed 463 checks and compared 5,081,550 samples, with exact first render and re-entry and zero callback allocations. This tip includes the separate Mix View slices awaiting the cumulative build.

The exact cumulative Release candidate is now `80eacfe8`.


## 2026-11-22 — current-main integration and Windows Release gates

Fetched main at `0ea10b8e`. Its catalogue service now supplies the Stack picker and Browser from one discovery job. The reconciliation keeps the landed automation menu and Export UI. The Classic Scope faceplate and controls remain intact and the interface, menus and catalogue use the ADI name. The window-loan slices follow as separate children at `6febf651` (DF-M60a) and `2aec0323` (Focus Match Locate). The paired DF-M60b candidate uses Engine's landed adapter `b1a9cee8` and adds owned dormant VST3 route coverage, including different Pre FX and Post FX signals.

The aggregate review candidate is `d355911d`. Exact candidate builds are pending. The base Windows Release is compiling with the director's job cap. The candidate adds internal-key FIR transform reuse, Scope trace layouts and Mid, independent Cumulative Maximum histories and the on-demand Align preview. Headless gates are separate from the Win live retest.

Remaining owner work for DF-M54. Align Apply needs a Window acknowledgement of non-Locate transport changes, including a Stop and Play between UI frames, before it can publish the agreed single Track Delay edit. Hear Removed needs one Engine-to-monitor delivery for the selected native stage's latency-aligned residual and a Window binding to the current device identity. Active Limiter suspension remains open: skipping silence advances neither its 128-sample convolver phase nor delayed audio. Carve and Focus IIR need the Engine's realized per-block key source identity and Window device-page loans. These owner points do not block the independent review build.


## 2026-11-20 — ADI-Shaper panel resumes after the audio fixes

**PR requested.** `clones/shaper-panel-audio-reconcile-20261120` at `e37c8d4e`. Review after DF-E59, then DF-E60. This gives the pending pens and panel stack a current-main base. The rack sanitizes input before the panel captures it, preserves Time's rendering and waveform memo, and repairs the existing stage state after each callback. Both Time history writers now drop invalid samples independently by channel. The two Time assertions failed before their writer change.

The exact x64 Release passed all six DSP suites. The integrated Pd, wave, panel and panel-session tests passed. The production shell with its panel sources compiled. The Pd merge keeps the landed automation clock and unit-only recall alongside the Time and wave migration cases. A sparse state omits both value encodings.

Win and the device owners still have the previously requested hooks for the normal wrench, the instance scope and exact Time transport revision. The headless panel and session tests exercise direct construction. Live acceptance follows the owner integration.

## 2026-11-20 — Cumulative Windows Release with Shaper fixes

The exact Release `aad803efe2cff1e1e06e34c278bb295334a96ea0` is built from `7510acd2` with the Mix View slices, the paired Engine and Session device-key patches, and DF-E59/E60. All 20 CTest suites passed, including the shipped Shaper Pd path. Separate software-component gates passed 906 Mix View, 324 Arrangement and seven Appearance checks. Routing passed 214 checks and the owned VST3 fixture passed 131. The package was independently read back.

ZIP SHA-256 `cc9c2119c9d970418b322d8a2e5d421cff4340bc974abdbe2994a53dcd5c678b`. ADI.exe `0c2d618a579014c9292a5c21b81e8274124722bfa47c93a8d5eeb31940f74987`. Scanner `493fd88dc946caa40173f6cb66733dfcf87ff65dc6659c8c41db49218bcc0c46`. The matching Win brief covers the Classic Scope, Spectrogram Clear, Spectrum, Focus Locate, key taps, idle work and Shaper Drive. Win handles the live checks on the director's idle PC. Land Engine's effective VST3 shape adapter before the loaned Session slice.

The existing ADI-Shaper panel is reconciled privately at `e37c8d4e`. Its Time delay tests first rejected both invalid-history paths and now pass with the five rack and kernel suites. The combined build preserves the landed split automation clock and the unit-only restore fixtures alongside the panel's Time and wave tests. The full Pd and software panel gates are running. The normal device wrench and exact transport revision still need the previously requested window and device-owner hookups.

## 2026-11-20 — ADI-Shaper DF-E59 and DF-E60

**PR requested.** `clones/df-e59-shaper-nonfinite-20261120` at `ff0c9a15`. Land first. The shipped seven-stage rack substitutes zero for a non-finite input and checks active stage state at the block boundary. An exceptional stage reset preserves the other channel and retains Drive alignment. Sweep discards the affected lane's old delay without visiting its ring, with a finite check at the write. The baseline reproduced 63 assertions across the fault and recovery fixtures. A second fixture reproduced two delayed dry failures; the repaired Release passes all five DSP suites.

**PR requested.** `clones/df-e60-shaper-drive-continuity-20261120` at `f8ef8af0`, after DF-E59. The old implementation failed 36 near-zero assertions on hot stereo audio. The first 3.125% of Drive now blends the transfer in within the existing oversampled path. The boundary is the first compensation knot, an ADI transition choice. Windows x64 Release passes all five DSP suites, including three rates, all styles, two trims, rising and falling arcs and the exact-zero and established nonzero fixtures.

Both were checked against the five cross-platform patterns in Win's 20 November entry. The cumulative Windows Release joins the Mix View, paired keys and these two audio fixes from main `7510acd2`. The panel's existing pens branch needs reconciliation in the rack renderer and the Pd fixture. Its shared opener and state feed still follow the Window and device-owner paths in the clones log.

## 2026-11-20 — Realtime Maximum inside Spectrum

**PR requested.** `mixview/spectrum-realtime-maximum-20261120` at `f998b2f7`, after Spectrogram Clear. It includes current main `7510acd2`. Realtime Maximum uses the same tap and FFT as the realtime trace, with an instantaneous rise and an exponential fall toward the current reading. A new subscriber cannot see a pre-admission window across a seek. Stopped silence settles and releases worker work. Clear is local to the view.

Windows x64 Release passed 493 analysis, 446 shared view, 906 Mix View, 324 Arrangement and seven Appearance checks. The additional broker fixtures first failed seven times on the previous implementation. ZIP SHA-256 `58c52a1b00ad906b85e2a57b6bb4b8467f1e5dae2f2cf2fa89ae254c7584cc57`. ADI.exe `eee67395813bb1086c84e38dc59418a053848f01bc434f10af60db5c77208200`. Scanner `855df2c195c42bd84fc324e10604542be0a25755ef32e28c63d1674b5a4b3c9d`. The archive and Win's retest brief are complete. Independent review reconfirmed that DF-M60(d) and DF-M61(a–c) are included.

The combined VST3 candidate is prepared at `dfc9d2cd`; the full combined gate has yet to run. The new DF-E59 and DF-E60 instruction takes precedence before additional panel work.

## 2026-11-20, morning — spectrogram Clear now fences the writer

**PR requested.** `mixview/spectrogram-clear-writer-20261120` at `ae821ba3`, after the neutral EQ and Clean change. A Clear in Scroll or Sweep uses the source position independently of the last visible picture. Pending and overwritten columns carry their first sample sequence. The second view retains its history. This change uses the existing analysis plan and tap.

Windows x64 Release passed 458 analysis, 438 shared view, 906 Mix View, 324 Arrangement and seven Appearance checks. An earlier fail-first software fixture showed the two visual faults with an unpublished worker backlog. No grouped-history experiment is in this branch.

Joined Release source `ae821ba381a1167ca7de35036cb8b037fd2a6609`. ZIP SHA-256 `6452b14bd52c3adc90eaf23cfe240f42b01039351d8c95fcf6386782bd830c87`. ADI.exe `8b821edac4bbbb2b97b29f35836f44e74fafd2de36f13f817c70f1b883519c5c`. Scanner `c734474fca00c02721bfc11eaf86461ea809250bc56c2718b543adea61d1468f`. This brief covers the cumulative analyser and neutral EQ checks. The paired Device Keys build remains the routing retest.

## 2026-11-20, morning — neutral EQ suspension and Clean offline intent

**PR requested.** `mixview/neutral-eq-suspension-dfm34-20261120` at `8fea4a7c`, based on `86fbc634`. This change is independent of the Engine VST3 adapter and the dormant-key branch. A pristine neutral EQ can suspend in realtime once it has proven an exact quiet path. A control edit wakes the EQ during silence, and the first new programme sample follows the authored setting. Offline intent keeps both neutral EQ and Clean awake. Stateful EQ and the Limiter retain their existing processing.

Windows x64 Release reproduced six expected failures in 911 EQ host checks and two in 107 Clean checks. The candidate passed all 911 and 107 with no Clean callback allocations or frees. The native serial EQ passed 72 checks with 248,832 sample pairs and no callback allocations or frees. Limiter, render intent and graph controls passed 280, 12 and 207. The remaining DF-M34 work is a state-preserving Limiter idle path and broader EQ tail classification. Engine owns the separate generic offline scheduler guard and Auto Gain Stage intent.

## 2026-11-20, morning — paired key-routing Release for win

The joined Windows x64 Release at `031bd65c1ca1507b362b043ab5a8a485b6d1426c` is packaged for live retest. ZIP SHA-256 `f368ee7f63c00970878a1673df3163ec753448c84fcf2c381b780a8ca24e78dc`. ADI.exe `764aaebefd76097cca870f09049fde8cacec60beff288c5d15802adf98323b61`. Scanner `b7168835e93ef96169874139add461f744d7e02fc3caee86853131a045792bcc`. The private brief covers dormant and active external buses at 48 kHz/256, the Cubase 44.1 kHz/512 tap and latency checks, Undo and reopening. Use the paired review build for routing while the landing follows the Engine dependency above.

## 2026-11-20, morning — dormant VST3 routing passes with the Engine adapter

**PR requested.** `mixview/device-key-shape-dfm60b-20261120` at `9a4064c8`, after the identity and Locate changes. Review the loaned Session hunks. Land the Engine lane's `engine/vst3-effective-key-shape` before this branch, or land both in that order in one window. The Mix View branch does not change the VST3 or CLAP adapters.

Exact Windows x64 Release against the old Session failed five of 214 routing checks and four of 131 owned VST3 checks. The repaired pair at `031bd65c` passed all 214 routing, 131 VST3, 129 document and 269 function checks. This includes dormant assignment, Pre/Post taps, removal, Undo, reopening, preservation of an already active bus and exact programme samples through a retap. The refused preparation retains the previous programme and the same receipt retries. The first reopened callback uses the stored key. The joined app build for win is running.

## 2026-11-20, morning — device identity and Focus Locate ready for Window review

**PR requested.** `mixview/device-identity-dfm60a-20261120` at `3f6b08b7`, after `mixview/cumulative-20261120`. Engine and Window review the existing loans. Paste, Duplicate and Browser insertion keep new IDs above retained devices. A legacy same-ID replacement checks the reference, format and UID. Undo and Redo restore the appropriate instance. A historical retiree cannot detach a current parameter capture. The exact Windows x64 Release baseline had 14 expected failures in 122 document checks. The corrected owner-tick fixture passed 129 document checks and the parameter replay suite passed 970 checks.

**PR requested.** `mixview/focus-match-locate-20261120` at `86fbc634`, after `3f6b08b7`. Window reviews the command drain and root accessor. The Locate guard waits for the driver's applied revision and two aligned captures, including same-position Locate. Record dispatch remains covered. The standalone mailbox failed eight of 14 checks before the fix and passed all 14 after it. Windows Release also passed 129 window-state, 458 shared-analysis and 269 function component checks. Main's two new collaboration files came in through #693 with identical compiled sources.

Joined Windows x64 Release source `86fbc6347e6ee62d0eaf495231d9ca33d5e42cc9`. ZIP SHA-256 `b6b9d99af00d84ae74e0d29be6ea4b8afbac4137099058051eaca1af5000b83f`. ADI.exe `85c4f4f6c7ca6632a9a772fa212c89b1c74ad8c3565ec7f8d59f385cfa04d2d3`. Scanner `daccd712cb5d7731223b7469d2c6ca651098200cd1ce974aee0f99eb06ac89a0`. The private release brief includes the install, catalogue, identity, Match and idle regressions. Live verification stays with win.

Keep #548 in the cumulative branch rather than landing the dirty standalone head. #558 and its three core families have successful hosted checks at their existing heads. Review after #558 in the established order, #560 → #562, #561 → #564 → #567, and #566 → #572. #555 remains a core-only draft with successful checks and precedes #570 along with #567. #573 stays after #570 and needs a hosted rerun because its latest jobs were cancelled. The six earlier analyser heads are already represented on main.

## 2026-11-20, morning — Classic Scope and the reunited Mix View stack

**PR requested.** `mixview/cumulative-20261120` at `08381edb`, based on main `b56b1348`. Take this as the cumulative successor to #674 and include the exact #548 ancestry. #579, #580 and #651 are already in the base. Keep the device-identity and Locate fixes as separately reviewed children.

The staged Classic Scope name covers the picker, panel, accessibility title and tooltip. Its upstream bitmaps and notice match the previously reviewed tree byte for byte. The Windows x64 Release component gates passed 430 shared view checks, 906 Mix View, 324 Arrangement, seven Appearance, and 269 function checks on the joined source. Schema and operation validation passed. The base's catalogue now comes from the landed scanner worker. The managed loader can require discovery for an old project identity outside the configured search roots. Include that case in the live retest.

The initial document fixture read the live parameter before the document owner tick delivered the Undo receipt. The corrected timing check showed the journal returning to the earlier edit and the live gain restoring on the regular tick. The separate same-journal replacement receipt reproduction remains with Engine.

## 2026-11-20, morning — reconcile the landed catalogue and record the exact red gates

Main at `917b22c0` includes #579, #580 and #651. The current review stack uses the landed catalogue discovery worker. It projects both formats from the accepted catalogue and publishes the same catalogue to the loader that serves inserts. The legacy local scan thread and loader wrapper are removed. The Classic Scope plug-in assets and notice are unchanged.

Two failures were reproduced in Windows x64 Release before their repairs. The document fixture recorded 14 expected failures in 122 checks. The accessibility and tooltip wrapper fixture recorded one expected failure in 430 checks. The settings and built-in device controls passed 330 and 165 checks. The direct transport mailbox fixture failed eight of 14 checks before the Locate witness and passed all 14 afterward, including the landed Record dispatch. The joined Release and full software component gates are running.

DF-M60(b) requires the Engine lane's `engine/vst3-effective-key-shape` before a Session routing change can preserve an already active VST3 auxiliary bus. That branch is still outside main. The held Session changes and the Engine adapter have a private joined validation checkout. Native EQ and Clean offline-suspension regression fixtures are staged for DF-M34. Generic offline graph suspension and Auto Gain Stage's offline intent belong to the Engine lane. The measured Adaptive residual keeps Limiter outside this suspension change.

## 2026-11-20, early — verify the standalone Clear correction on the cumulative rehearsal

The default-history correction passes with the familiar one-hop analyser. The source position passes through immediate, staged and overwritten history columns. This changes only the clearing view's pixels and Sweep origin. There is no new tap, transform or worker.

Exact Windows x64 Release passed 452 broker checks, 436 view checks twice, 906 Mix View checks, 324 Arrangement checks and seven Appearance checks. Each had zero failures. Keep the default-history correction ready for review in the established order. Its private source excludes the grouped experiment. The designated cumulative review release and DF-M60 work still follow #579, #580 and #651.

## 2026-11-20, early — fence a spectrogram Clear at the writer

The software-peer Release test reproduced two failures in 436 checks when the worker was four columns ahead of the displayed picture. Scroll showed the four earlier columns after Clear, and Sweep used the stale displayed series to place its origin. The fix compares each column's first physical window to the position captured at Clear. The same 436 checks passed twice, including the unaffected sibling display and exact Scroll and Sweep pixels.

The default-history split keeps just the column position through its existing publisher, including under backpressure. It can be reviewed independently of the grouped-history experiment. Its current-main projection is in the component build queue. This is a private test result and the current review build remains the one recorded below.

## 2026-11-20, early — complete the shared spectrogram history proof

The private exact Windows x64 Release broker passed 486 checks twice. The previous broker had 16 expected failures in 477 checks. The first grouped candidate then exposed competition between ordinary and grouped history at a full byte budget. The next revision exposed starvation when both frozen readers released together and an unneeded publication to the ordinary Scope and Spectrum. The final tests preserve both readers' first recovered columns, release staged bins in order, and leave the ordinary picture untouched on a grouped-only update. Cleanup and a revision change discard incomplete groups without extra transforms. The two views continue to share one tap and FFT plan.

The saved reference comparison separates input hop, group size and horizontal display speed. Two settings share the same static input hop and group size but have different measured screen speeds. The remaining reference check measures those clocks separately. Grouped history and the reference follow-up stay private while the review order and native cadence are outstanding.

## 2026-11-20, early — validate the Focus preflight matrix and isolate Adaptive cold history

The exact baseline, forward reuse and shared inverse builds completed all four untimed Focus profiles. They produced identical programme, key and output fingerprints per profile, with 39 completed jobs and zero deadline misses. The external-key work counts match across all three. Internal work counts differ as expected. Matched callback timing remains deferred.

A separate 104-check Adaptive gate compared equal 16,384-sample silence histories at 128- and 256-frame callbacks and split and unsplit programme delivery. Every equal-history split matched exactly. Adding 128 silent samples also matched at both rates, with true peak off and on. Moving either side of the boundary by one sample changed 75 to 228 scalar samples, up to 2.98e-7. The aligned cold-start residual remains in three cells, so sample phase alone cannot explain it. Adaptive still has no exact cold-omission guarantee. The repeat was byte-identical. Neither proof changes production or uses timed CPU samples.

## 2026-11-20, early — rehearse the cumulative merge on the current main

The local rehearsal intersects #651 with the full-window Mix View in two shell files. It keeps the docked workspace full size, applies the reviewed Arrangement names bar layout, and hides the bar before the first docked frame. Closing and detaching restore the original ruler alignment and active controls. The deterministic Stack release fixture is included. Both the before-main rehearsal and the current-main rehearsal passed 906 Mix View, 324 Arrangement and seven appearance checks. The function, document and shared-analysis checks also passed at 253, 77 and 452. The branch remains a local rehearsal until the review order is satisfied.

The deferred Focus timing harness is staged at 192 kHz and 512 frames with one and ten nodes and distinct internal and external key routes. Two untimed runs on the shared-FFT candidate were identical and verified 49,152 samples of latency, 39 completed jobs per cell and zero missed jobs. Wall time and thread cycles have separate warmed passes for the later matched run.

## 2026-11-20, after midnight — make the Stack release assertion deterministic

An extra repeat of the earlier software-peer shell hit one intermittent assertion. The test checked the rectangle on a wall-clock frame after End, by which time the intended easing could already have moved it. The fixture now stages an intermediate pose, checks the exact release origin and stable tile, and checks resumed enlargement at the model's next deadline. The one host gesture and one labelled Undo remain covered. The exact test-only MSVC Release shell passed all 901 checks on three sequential runs. Queue the fixture with the next cumulative review. There is no change to the application behavior.

## 2026-11-19, night — reproduce grouped history at the shared broker

The new private spectrogram fixture ran 465 Release checks with six expected failures on the current broker. Raw one-hop history still shares one tap and transform plan with the comparison. The unfinished group becomes visible early, then Clear and seek have no first contributing sequence to reject an old peak. The contract is one publication per complete group, exact per-bin maxima and a view-local Clear fence on the first contributing window. It also preserves the second viewer and starts a fresh group after seek.

The three-hop fixture pins transport and subscription behavior independently of the native preset cadence, which still needs a live measurement. The scalar grouping proof remains green. No product setting or review package changed.

## 2026-11-19, night — verify Classic compression, spectrum histories and Limiter cold silence

The private fixed Classic compressor envelope passed all five saved stereo renders, 4,680,320 frames. The worst error was 1.49e-8 peak and 6.20e-11 RMS. It also matched the direct gain oracle bit for bit, including across 17-frame processing splits, with no callback allocation or free. The fixed settings proof is ready for later integration review.

The private spectrum history proof passed 28 checks with no update, read or reset allocation. It verifies the source-derived realtime maximum's immediate rise and 20 dB fall over one second at three hop sizes, plus the realtime and cumulative average, cumulative maximum and sigma laws. Drawing reads do not advance these histories. Native editor cadence, calibration and mode changes are separate.

The Limiter cold-idle matrix repeated 600 checks across 64 settings. All first programme blocks match exactly, and 61 delayed renders pass the exact gate. Three Adaptive 1x cells differ in 2 to 10 scalar samples after skipping cold silence. The largest difference is 2.384e-7. Retain the exact failure and the dither and pending-PCM exclusions before any broader suspension work. This is a private test result, with no change to native tail declarations.

## 2026-11-19, night — check the Focus overlap boundary and complete the Mid suite

The updated private FIR replay compares 28 exact float and double arrays across 1,870,828 stereo frames. One case explicitly exercises External, Internal, Internal captures so the shared inverse encounters different preceding programme and key tails. Copying one overlap ring onto the other made that case fail in both precisions. The candidate adds to each ring independently and passes with the same latency and zero missed jobs.

The complete shared-analysis Release target also passed all 457 checks with the optional Focus Mid projection prepared against the current cumulative source. The isolated red and green receipts still establish what the new fixture detects. Neither private proof changes the current review build.

## 2026-11-19, night — reuse identical Focus FIR work

The private 192 kHz Focus proof now avoids duplicate programme and key FFTs when an entire internal-key capture has identical inputs and no active phase change. It reuses the inverse only when both source tags permit it, then adds it to each independent overlap ring in budgeted passes. Separate histories survive a route or kernel change. Fully internal ten-band processing spent 44.1% fewer counted convolution operations at 192 kHz and 43.7% fewer at 48 kHz. External and phase-processed streams keep their own transforms. These are operation counts, with CPU and the external-route callback limit still to measure.

The Release Focus suite passed 424 checks with zero callback allocations or frees. All 26 extra F32/F64 comparisons, 1,772,306 stereo frames, preserved audio byte for byte, latency and job counts. The fixture changes internal and external keys inside a capture and admits same-latency Q, frequency and enable changes while jobs are in flight. All jobs met the counted deadline. This is local proof for DF-M13, outside the pending production review branches.

## 2026-11-19, night — close two private component proofs

Fixed Flat Tilt for the compressor key EQ passes all nine saved streams at their original rates and block sizes, across 1,190,849 stereo frames. Peak difference is 1.49e-8 and RMS difference 1.88e-9. Whole blocks and 17-sample segments match byte for byte. The test uses the unchanged authored matched sections and Clean engine, with no callback allocation or free. Moving Flat Tilt remains gated.

The focused waveform now has a private proof for Mid extrema calculated from paired samples before binning. This matters for opposite-polarity samples. The isolated Release fixture failed the three new checks at baseline and passed all five with the fix. The optional Mid projection has no storage or sample arithmetic when it is unrequested. Classic Scope retains its source's separate Left and Right choices. Both proofs remain local and unregistered, with no new review build needed.

## 2026-11-19, night — pace the fixed Split de-esser prototype

The private fixed Split proof now schedules stereo convolution across each 128-sample hop and shares its prepared kernel spectra. The two channels keep separate histories. The last phase is at frame 94 or 110, leaving the 256-sample convolution delay and the total 512/512/768-sample delay intact. The bounds are 48 or 56 phases per hop and at most one fixed-size phase at any sample. This is a work bound with CPU timing still deferred.

MSVC Release, Debug and the portable scalar build each passed 249 tests with zero callback allocations or frees. A failed replacement and stopped reset were exercised in mid-hop. Refusing a nonfinite kernel or invalid key route preserves the prior stream. All six full saved 44.1/48/96 kHz replays match the prior ADI output byte for byte. Release also preserved both 48 kHz cases at blocks 127, 129 and 511. Split remains a private component proof. The existing Wide branches, registration and the current review build are unchanged.

### 2026-11-19 — Bound the Limiter's silent-start case

Windows Release passed all 288 native Limiter checks. Two actual Transparent instances with dither off took 117+139-sample segments at 48 kHz. Omitting 64 leading zero blocks preserved the first programme and its delayed output byte for byte. The history control admitted a second programme, then omitted silent callbacks on one instance. It moved real buffered samples into later callbacks while the continuously run instance was already silent. This narrows the available idle optimization to prepared histories that are proven empty. It does not give a general post-programme release bound.

### 2026-11-19 — Graph proof for the neutral EQ suspension slice

The staged DF-M34 candidate limits its zero tail to an EQ that has only processed a neutral Minimum-phase plan. A stopped format handoff can retain that history proof. A changed owner revision wakes the EQ before its first new callback. An EQ previously used nonneutrally stays running. Offline mode also keeps it running.

Exact Windows Release passed 909 native EQ host, 72 native serial, 136 EQ pipeline and 124 backend checks. The real Graph skipped the neutral EQ during silence, woke it on the gain edit with silence still present, and applied the gain on the first resumed block. Float and double sample comparisons, the 512-frame to granted-format handoff, and zero callback allocations passed. This is staged for the DF-M34 order after the current landing sequence. Limiter and stateful EQ tails remain separate work.

### 2026-11-19 — Verify the default EQ after omitted silence

The exact cumulative Windows Release EQ host suite passed 887 checks. Two real backends used 17+47-sample segments at 48 kHz. One omitted 64 silent blocks after a nonzero prelude. Both precisions resumed bit for bit at zero latency and took the same first transition on a subsequent owner gain edit. The callback allocation gate stayed green.

This supports a narrow settled, pristine default case without an unconditional reset. Keep other modes running until their histories are proven settled. Owner edits must wake the native path before they produce an offer, and offline calls require the separate Engine fix.

### 2026-11-19 — Export and normal-quality offline suspension regression

**For Engine.** The test-only branch `mixview/offline-suspension-regression-20261119` at `13ed3175682727019a63de901e53bc74f2df606a` demonstrates the ADR-0043 d5 gap through the normal Session entry point. Exact Windows Release has 25 checks and only two failures. A zero-tail device is skipped on a silent block in both an explicit export and a normal-quality offline render. The live suspension control, offline-to-device setup, and export-quality intent checks pass. The branch adds only the reproduction and is not a landing candidate by itself.

The Graph suspension decision currently ignores both processing contexts. Preserve offline execution separately from export quality. Export must keep its existing quality flag. Freeze and other normal-quality offline work need the suspension exclusion without selecting export quality. This matters before expanding finite-tail native effects.

### 2026-11-19 — Reproduce the remaining DF-M34 tail declarations

Two headless native-host fixtures now expose the outstanding default-tail behavior. Windows Release EQ host passed 878 of 879 checks. Its only failure was the inherited infinite tail. The default impulse remained sample-exact and its callback allocation gate passed. The Limiter suite passed 284 of 285, with only the default finite declaration failing. Prepared silence stayed exactly zero with dither off. With 16-bit dither on, zero input produced nonzero output and retained the infinite declaration. Preserve that audio when making quiet modes eligible for suspension.

The implementation needs a wake-safe prepared history path and a separate hold while latency or configuration is pending. The EQ's current reset calls prepare. The limiter reset clears its latency offer. Neither is a suitable unconditional suspension callback. The next real graph gate will cover waking with current settings, delayed output and both idle and pending work.

### 2026-11-19 — Reconcile DF-M29 through DF-M42

The cumulative branch carries the EQ precision handoff, deterministic offline plan edits and parked-failure recovery in DF-M29–31. It carries Clean's quiet recovery, native activator recovery, compressor preparation and buffer guards, and the independent native audio and Stack undo tests in DF-M32–33 and M36–39. The live EQ plan still publishes asynchronously. The unchanged-format gate directly tests the EQ hold window. Engine review and a deterministic hold test for the other hosts remain separate. The Clean make-up ramp has numerical coverage and still needs the requested listening check.

DF-M34 has one native function with measured suspension and wake coverage, Clean. Native EQ and the Limiter chain still inherit the infinite tail. Their future declaration needs to preserve delayed samples, key-driven state, active dither and in-flight configuration. DF-M40 waits on DF-M60. The earlier generic gain-panel freeze has its sparse parameter feed gate and Win's saved live pass.

One DF-M42 path remains with the scanner owners. Cold CLAP loading on Project Open can synchronously scan from the real loader, even though the picker discovery uses a different background loader. The scanner's zero-directory-scan Project Open gate also records this under its own plan. Use a fresh loader and persisted owned CLAP ref to test that path independently of the picker. The other DF-M42 UI and unavailable-key recovery checks are present.

### 2026-11-19 — Measure the existing full refresh on a refused key

The same owned scenario now exercises the existing full Session refresh directly after one committed route change. It attempts key preparation once, reports the intended failure, keeps the prior graph and applied sequence, and calls the original recipient on the next block. The output is exactly the original programme. Retrying applies the same route without a second Undo entry. The single failing assertion out of 212 is that the realised Session model already exposes the new route after the failed rebuild.

DF-M60 (b)'s full-refresh fallback must restore the prior realised route and key intent upon failure before retry. Capture the original SDK intent separately from declared width and keep the durable edit and receipt pending. This proof is specific to the owned refusal and does not establish rollback for arbitrary third-party SDK failures.

### 2026-11-19 — Reconcile the older Mix View register rows

The cumulative branch contains the implementation and headless gates for DF-M4, M10, M19, M21, M22 and M24–M26. These cover changing audio format and resuming analysis in place, restored Stack settings, spectrum slope, native activators and add menus, Compare/Average/Classic Scope, the detached analyser return, and withdrawal of reserved slots. Live acceptance remains separate. The retained Ducking test fixture has no production producer or reserved slot.

DF-M23 remains with Win's carrier and chain-placement ADR. The director's whole-set replacement and one-Undo rule is settled. The previous private preset prototype predates the retained-device-ID fix. Its add planner uses the current SQL maximum, so it can recycle the ID of a removed native function. Bring forward the retained-ID floor within the captured transaction when the preset policy is settled, including a replacement of the same native type. Its compatible identity metadata cannot distinguish a genuinely new device from the retired instance.

### 2026-11-19 — Add a device-key preparation refusal gate

The new owned-device fixture runs through ProjectDocument with the transport advancing. A shape-changing recipient can refuse its first key preparation before changing prepared state. The same committed Post FX route is then retried. The gate requires the first rejected callback to keep invoking the old device and produce the identical programme, while the project keeps exactly one stored Undo step. After retry the key must arrive without another history entry.

Windows Release on the prior routing code had three expected failures in 211 checks. The old code skips preparation and its refusal, publishes the receipt immediately and cannot deliver the key on retry. The separate baseline DSP, journal and last-published-state controls distinguish those failures from an initial fixture error. Keep this headless test with DF-M60 (b). A genuine failure can mark a shared device node unready during the full rebuild, so preserving the old graph pointer alone is insufficient evidence of DSP continuation. The engine owner should review that boundary separately from SDK return handling.

### 2026-11-19 — De-esser and Gate Release output preservation

The cumulative Release libraries repeated 162 saved outputs over 88,333,120 stereo frames. De-esser's 112 outputs are byte-identical to the previous accepted build and each still passes the original native peak and RMS bounds. Gate's 25 incremental and 25 complete requests are byte-identical to the accepted output arrays and retain the same verified reference hashes. This closes the Release replay check for the two reviewed branch pairs. Runtime registration still follows the native function queue.

### 2026-11-19 — DF-M18 saved-output verification

Correction to the preceding entry. The near-Nyquist source comparison already existed. Replayed all 16 saved cases with the exact latest Windows Release key EQ libraries. All pass the established peak and RMS limits across 2,342,912 stereo frames, including the high-order 20 kHz band-pass and near-edge Tilt. The 10.449 dB finding measures the difference between ADI coefficients built at the host rate and at 384 kHz. The verified host-rate response should be preserved. Keep the generated magnitude test and the existing source-policy decision when reviewing #561.

### 2026-11-19 — Combined Windows gates for the pending dynamics branches

Rehearsed the published branches after #555 in review order: #558 `fa3a1d3f`; #560 then #562 `c37b86e0`; #561, #564 and #567 `9b7f577e`; #566 then #572 `7d3bd050`; #570 `117cd027`; and #573 `8f310b71`. Once Hold is reconciled, the same cumulative proof requires only the shared CMake resolution. Keep the serial EQ and native Clean registrations and add the six core modules and test suites once. This stages a future integration proof. Only the existing native Clean function is available in the review build.

Windows Release passed Matched Filters 43, De-esser 236, Key EQ 1,346, Gate 371, Filtered Clean 236, Opto 309 and Parameter Feed 33 checks. The six audio suites reported zero callback allocations or frees. The Key EQ centre-magnitude audit still records up to 10.449 dB versus its 384 kHz construction. That is the measured host-rate response and still needs source comparison before the Key EQ policy changes. The Filtered Clean and Opto publications remain behind their review dependencies.

For zero Hold, a separate precise-float Windows comparison against the Classic Scope Release source produced bit-identical output over 884,736 samples. It exercised float and double I/O at 44.1, 48, 192 and 768 kHz, mono and stereo, internal and external key, partial linking and M/S, segmented threshold edits, automatic release and make-up, invalid samples and reset. Both raw result SHA-256 hashes were `93700dd5a5d182545a598e3240170a8dda9c81b3a976edf4368baa9d95b5e1e7`.

### 2026-11-19 — Rehearse the Clean Hold integration and audit panel republishing

Projected #555 `2a39ffb1` onto cumulative `86092dda`. The conflict reconciliation retains the Clean input bounds, denormal scope, unity copies, and make-up ramp alongside the fixed Hold maximum and post-envelope. Hold remains core-only. The existing native control set uses zero Hold. Reset clears both detector and Hold history and rejects incompatible settings before changing the stream.

The test-only projection passed 197 compressor checks in Windows Debug and Release, comparing 643,072 samples with zero callback allocations or frees. The cumulative Release also passed 104 native Clean host checks with zero callback allocations or frees. The tests cover invalid samples during active Hold, a refused reset mid-block with exact continuation, and an accepted reset matching a fresh stream. #555 stays on its existing review branch until its turn.

DF-M60 (d) is already covered in the cumulative candidate. The panel publication test changes sidechain width from 0 to 2 and back on the same attached instance, retains the earlier snapshot and reuses the unchanged publication. The document test changes and clears the processing issue through the provider with availability and gesture identity preserved. The narrower #651 head still needs the cumulative width comparison before the row can close.

### 2026-11-19 — Windows follow-up for VST3 key shape and retained identity

**For Engine.** Windows Release verified the adapter-only delta from `b1a9cee8` on the 107-check owned VST3 fixture. It clears all four default-active preparation and SDK reactivation failures from the earlier run. Post FX, Pre FX, remove and duplicate receipt on an already active bus preserve programme samples and the existing prepared reader. The four dormant-bus failures remain in the Session route path. They cover first assign, retap, Undo and immediate reopen. The Windows proof used the owner's exact adapter delta in a private variant. The adapter still lands through the Engine branch.

The document test now also replaces a plug-in reference's format and UID through legal remove, unregister, register and insert operations in one journal group without changing either numeric ID. Windows Release reproduced both expected new failures. The old resolver keeps the Compressor instead of attaching the CLAP Gain, then Redo repeats it. The expanded document gate has 122 checks and 14 failures, including the previous 12. The compatible Undo control restores the retained Compressor and its authored state. The retained identity guard will compare typed format and UID alongside the ref ID. This prepares the DF-M60 working branch for the actual #651 landing.

### 2026-11-19 — Classic Scope naming and stable native function drops

**PR requested for the cumulative review after #651.** `mixview/classic-scope-review-20261119` is pushed at `86092dda77f2d7c81aeed09eefd0c60927c7caee`. ADR-0251's Classic Scope name now appears on the Analysers page selector, in the detached analyser mode selector and on the panel's accessible title. The licensed original image tree and notices match the earlier tree byte for byte. The lightweight All/Info and Focus waveform views remain their separate Scope views. The existing software raster and capture-lease gates passed with the three new label checks.

The native drop regression changed the selected destination during validation with the original drag source still alive. The earlier Release failed one of 253 component checks and submitted a move. The correction retains the original track and capture, rechecks both components after callbacks, then consumes the same drag once. Normal same-track moves and stale-target refusal remain covered.

Exact Windows Release passed 900 Mix View shell, 253 function, 77 document and 452 shared analysis checks. The new package includes the preceding EQ, detached analyser and activator work.

- `ADI-MixView-Classic-Scope-86092dda77-win64-Release.zip` SHA-256 `e33eb3c8867fcc64fbf362af421b5187053f4c1bb608d8876c24f60c2853e110`
- `ADI.exe` SHA-256 `515175f3402ba3c391738343da994bc12c89062856a1ac84fa08b9c59bb23b05`
- Scanner SHA-256 `44b401a8b88f6dae4510afaada8af023973f550c4c8933a98e09aa1dedd87cbe`
- Corresponding source SHA-256 `cd8afa5c63ee970aa4247ea50bf6b21a5cfa4041a36ad574fafeafcf15d0205b`
- Claude brief `ADI-Q-MixView-Classic-Scope-86092dda-CLAUDE-RETEST.txt`

### 2026-11-19 — Recheck the outstanding Mix View PR dependencies

On main `88e2d94e`, #579 and #580 are CLEAN with 21 checks each. #651 is CLEAN with 23 passing checks and its expected Pd64 skip. Win's landing order remains #579, #580, #651, then one cumulative submission. The current cumulative `e43a8236` already contains exact #548, #579 and #580. A direct #548 landing after #651 would conflict in four shared files. Its code is already present in the cumulative branch.

The six analyser heads #559, #563, #565, #568, #569 and #571 are in main. Projected onto #651, #558 still merges cleanly. Its three children can follow as separate chains: #560 then #562, #561 then #564 then #567, and #566 then #572. Each chain merges cleanly against the matching projected base. Landing one sibling ahead of another needs reconciliation of their shared CMake registrations and fresh checks. #572's reviewed head is now `7d3bd050`.

#555's Hold implementation is still outside the cumulative branch. It overlaps #651 in the compressor core, its test and the foundation guide. Carry the non-finite and callback safeguards when reconciling Hold. #570 follows both #555 and #567. #573 follows #570. Its compiler fix is already represented in main, while Opto is still outside and the last hosted attempts were cancelled. No branch has been advanced on the basis of a stale CI result.

**For Engine.** The default-active VST3 adapter handoff at `b1a9cee8` is recorded under DF-M60 (b). Its effective key-state patch is staged privately for the Windows fixture that separately measures already-open preparation and dormant-bus routing. The adapter branch keeps its own review and landing.

### 2026-11-19 — #651 required checks complete, legacy receipt finding for Engine

**PR requested.** The existing #651 head `c2a3b8f7196fa75fb608429700b5a13a459652e2` is CLEAN, with 23 passing checks and the configured Pd64 skip. Win can land it in the established #579, #580, #651 order. The cumulative work follows the actual merge.

**For the Engine ParamOps owner.** The test-only branch `mixview/param-replacement-receipt-regression-20261119` at `eb41c1210dc464de45fd62c1813fb58cc4c6879c` reproduces the distinct receipt-ordering issue ahead of the DF-M60 (a) resolver. The real journal group removes A, inserts B at the same legacy numeric row ID and writes B's gain to 0.625. It commits the correct reference and gain to the store, then pumps the parameter receipt before any Session refresh. The still-attached A receives no write. Delivery incorrectly becomes `Invalidated` with zero pending batches and reports that the captured runtime incarnation vanished. The expected result is one pending `AwaitingAttachment` receipt for B. Windows Release had 973 checks and only this added failure. For the inverse group, verify that B's parameter operation before the final insert cannot touch restored A. This branch is a reproduction for the owner, outside the Mix View loans, and should not be landed on its own.

### 2026-11-19 — Preserve the clicked native activator operation across revalidation

**PR requested for the cumulative review after #651.** `mixview/native-activator-review-20261119` is pushed at `e43a823637d0326d856abd2f5a052a060742eb00` on top of the EQ review. The direct component fixture proved two reversals on the earlier source. Revalidation of the same identity could change the action from remove to bypass or from recover to remove. Snapshot the action before validation can republish the device. The current guard still refuses a stale identity. Native removal and recovery, ordinary plug-in bypass, and their existing one-operation route are covered.

Exact Windows Release passed 250 function component checks, 77 document checks and 900 Mix View shell checks. The ZIP and its manifest and handoff hashes have been read back.

- `ADI-MixView-Native-Activator-e43a823637-win64-Release.zip` SHA-256 `d5f77c7bab87a8d02fc91a00004f1d4abcd7d3868b5c46fdf5149bea15d51d95`
- `ADI.exe` SHA-256 `39aef775d8a754f65ec914b63ffe9ab824979e2d8b28dd666237e97fb5b52335`
- Scanner SHA-256 `44b401a8b88f6dae4510afaada8af023973f550c4c8933a98e09aa1dedd87cbe`
- Corresponding source SHA-256 `00dd035fa3e2a0df0acd17a3317473904a79abf2fff98974e8583ddebac7edab`
- Claude brief `ADI-Q-MixView-Native-Activator-e43a8236-CLAUDE-RETEST.txt`

### 2026-11-19 — #651 Windows Debug shell passes

**PR requested.** On `c2a3b8f7196fa75fb608429700b5a13a459652e2`, the actual merge `bd1e8f9a1b3791a4480eec40e9d245b759d1c548` passed the full Windows Debug shell in 60.91 seconds, all 27 tests in the UI job and the following hosted smoke. macOS and Linux UI also passed. The first three failed Windows runs had all stopped at `mixViewShell` once checkpointed. The new run passed the unchanged test coverage with the smaller fixture frame. Direct exception status from the earlier failure remains unavailable. Win can review and land the current #651 head once its remaining core leg is green; the next cumulative branch still waits for the actual merge.

### 2026-11-19 — Keep the original EQ tail on an unread same-latency reversion

**PR requested on existing #651.** `c2a3b8f7196fa75fb608429700b5a13a459652e2` includes the fail-first follow-up to DF-M60 (c). A Minimum Phase → SVF offer and return to Minimum Phase before the owner reads it used to switch the next physical block to SVF, even though both plans had zero latency. The Release fixture had two failures in 143 checks, including a changed filter tail. A return to the committed settings now competes with the owner's promise before admission, even at equal PDC. The second control exercises a promised 0-to-0 change and its separate reversal. The 384-sample lookahead and ring-priming cases also pass.

Windows hosted Debug job `135781048113` reached `mixViewShell` and stopped there after every earlier instrumented fixture returned. The new checkpoints bracket construction, docking, compact activators and the real document and seek cases. This fixture alone held three long-lived root components on the stack. Local Debug compiler listings put its frame at 292,264 bytes, on top of main's 549,624, before deeper calls. Giving those components heap storage reduces the fixture frame to 72,184 bytes and keeps the test order and checks. The hosted rerun will show whether the failure persists. The fixture change touches no shipped source.

The matching cumulative review build is based on `daf6b7da76968b73dd246a96e01f9bf020e2f713`, on `mixview/eq-reversion-review-20261119`. Fold it into the single cumulative review after #651. Exact Windows Release passed all 900 Mix View software-peer checks and the four EQ suites. The core passed 143 checks, the EQ host 875, the serial core 119 across 375,808 samples, and the serial backend 124 with zero callback allocations or frees. The review archive and Claude handoff have been verified.

- `ADI-MixView-EQ-Reversion-daf6b7da76-win64-Release.zip` SHA-256 `2deeb3f429a90275a36e58578a78d27bd5e4557ece236a127192026f4993e573`
- `ADI.exe` SHA-256 `ebad81934ed268495ffbfa6c5275dda120ff2e6f7699b42499f6ca8ba062db1b`
- Scanner SHA-256 `44b401a8b88f6dae4510afaada8af023973f550c4c8933a98e09aa1dedd87cbe`
- Corresponding source SHA-256 `9aa608873cddc21a3072f21adc6068203de8c8a5caf6e92772579b95a002fb07`
- Claude brief `ADI-Q-MixView-EQ-Reversion-daf6b7da-CLAUDE-RETEST.txt`

### 2026-11-19 — Default-active VST3 key adapter review

**For the Engine adapter owner.** The Windows Release owned-fixture gate now runs 107 checks. It reproduces the four dormant-key failures and four distinct shape failures on a VST3 whose auxiliary is already active. The SDK keeps two auxiliary channels while toggling the key intent on and off. Each toggle currently invalidates the graph's preparation stamp, and the following same-format prepare reactivates the SDK. The two native adapter decisions use raw `keyRequested_`; actual activation uses `defaultKeyEnabled_ || keyRequested_`. Please use the effective activation for the preparation stamp and prepare guard. DF-M60 (b) will then ask for intent changes without needless re-preparation. The fixture also covers programme continuity, the existing reader, and the graph identity across a duplicate route receipt. No adapter change is part of the Mix View branch.

The reopened dormant bus can take its stored intent inside the existing `Session::resolveNewRows` loan before the first rebuild. The route-edit path must record a successful fallback on the actual applied receipt, so the presentation coordinator does not rebuild it a second time.

The private Capture Locate regression has seven expected failures in 117 Release checks. The Carve stage audition control has two expected failures in 126 Release checks across 400,384 compared samples. Both are held behind the current owner and landing order.

### 2026-11-19 — Locate the repeated Windows Debug shell crash on #651

**PR requested.** The test-only checkpoint commit `5500f46598e2544c35fea0bcd797ffc8452291dc` is on the existing #651 branch. The first Windows Debug job `135741209179` and its retry `135761332025` failed with a segmentation fault on the same synthetic merge `d1e1f98b1a5d8674b7d50fa883de3838d02cab47`, after identical software render files. Neither log identified the failing fixture. A local MSVC syntax check with optimization off passed. The new hosted run records entry and return around the remaining fixtures and around the last rendered Arrangement fixture. Production sources are unchanged. If CTest omits the process exception on the next run, please collect the executable's exit status or dump on the hosted Windows runner. The existing Release gates remain 753 Mix View checks and four audio suites at `7391bbff`.

Read the new Win entry at `88e2d94e`. The Window loan covers the generation-keyed detach loop in `ProjectDocument::synchronise` and the transport Locate revision at command drain with a pass-through accessor. The detach worker and tests are staged in DF-M60's order, and the transport change follows DF-M60. Both request the Window lane's review.

### #573 Windows compiler compatibility

The failed Opto Windows job stopped in inherited `param_ops.cpp` at MSVC C4864 before reaching the Opto tests. The existing #573 branch now carries main's exact compiler fix from `85c5ab47`, preserving its author. The standalone Windows x64 Release Opto module at `8f310b710fde45be754379469fa4315230b9dcb9` passed 309 checks with zero callback allocations and frees. The hosted workflow will validate the inherited translation unit on its newer compiler.

**PR requested.** Re-review the existing #573 draft at `8f310b71` after its parent stack. The Opto runtime stays unregistered at this stage.

### DF-M60 expanded identity and dormant-key red gates

On the current review stack, the expanded Windows Release document gate ran 118 checks with 12 expected failures in Paste, Duplicate and incompatible legacy replacement. Both Browser cases passed. The owned VST3 gate ran 90 checks with four expected failures. It now distinguishes the first post-FX samples from Pre FX, preserves the complete programme comparison, and reproduces Undo and reopen. The fixtures are staged privately for the cumulative correction once #651 lands. The existing phase and monitor paths are outside these fixtures.

### DF-M25 detached analyser returns to its source in Analysers

The detached analyser's Mix View action opens the matching Analysers page with the displayed channel. It respects the preferred docked or separate workspace and selects a valid fallback if the old source disappeared. Stack keeps its filter and group when opened later. The action adds no project edit or Undo entry.

The fixture reproduced seven failures at `e38090b5`. Exact Windows x64 Release `a64cd847a1893af880c35c7c7e01cf26e3813b6e` passed 900 Mix View component checks and the three shared-analysis and Mix Functions CTests. The retest brief covers Phase, the same-channel return, excluded Stack groups, two solos, the detached workspace and the removed-source fallback. ZIP SHA-256 `46cb64c9ffaac7b397ccd186faac55b5afc7d4b0709c983cca1da56f782357d9`; ADI.exe SHA-256 `01c047d26ab19ba8f68c6344615fb4bb35bba81d7b648570c46878b3781594c9`.

**PR requested.** Include `mixview/detached-analysis-return-20261119` after Main Meter Link. The Window review is limited to the existing return callback.

### DF-M53 Main meter Link mode

The Main meter offers Link with one combined Dynamic reading and a central range bar. Peak, RMS and holds still read the individual L/R channels. The independent Link interval starts from fresh samples and shares the active physical tap. It uses the existing weighting and reset controls. The linked calculation runs only for the Link profile. The monitor control remains independent.

The measurement stub failed five intended checks. The UI stub failed five more out of 428. Exact Windows x64 Release `db9a9bb78e824fe0510212d77ee1c98cdf659953` passed 893 Mix View shell checks and all four spectrum, shared analysis, stereo meter and Mix Functions suites. The component checks cover shared tap, separate interval, untouched Stereo readings, no monitor command, and zero meter demand when hidden. The retest brief covers the reference reading and visible behavior. ZIP SHA-256 `4deb027238a940cbe55016af35b46f0b9b1b27e1dee4cc7440c00ee8dede8677`; ADI.exe SHA-256 `ff4470581bdc7d4cea7ab484469f38cd62d33dad7e8a8a44865270d566a42f1f`.

**PR requested.** Include `mixview/main-meter-link-20261119` after the spectrogram history optimization. The #651 Windows rerun remains a separate gate. Its failed job checked synthetic merge `d1e1f98b` over `bedee5ab`, whose own hosted Windows Debug shell passed.

### #651 Windows Debug shell gate

The hosted Windows Debug shell test segfaulted after its first nine software renders at `7391bbff`. The other 26 tests in that job passed, and the macOS and Linux shell gates passed. The job produced no stack or dump. Both the previous #651 UI head and the Arrangement parent passed the Windows shell. The exact Windows job is rerunning. The local 753-check Release Mix View gate covers a smaller path. The next diagnostic will mark the end of the live-parity fixture and the following shell helpers if the crash repeats.

### DF-M55 unchanged spectrogram history

A spectrogram that already shows the current publication skips the clear-prefix lookup. A new publication finds the first serial after a local clear by binary search. The source-driven comparison covered 49,923 ordered and gapped histories, with up to 128 comparisons on the earlier unchanged path and zero now. The Release software-peer gate at `e17abc0adc8939c09916f78b462b685d2aa5fa1c` passed 422 checks, including the retained history, pixels, palette and freeze regressions. These are operation counts and image checks. Live timing remains with Claude.

**PR requested.** Include `mixview/spectrogram-raster-idle-20261119` in the cumulative review after the one-bar Scope delivery.

### #548 Windows rerun

`eb5c68b8aa1b26524eb39b3a48d85d5261190d18` now has 21 successful hosted checks and a clean merge tree with current main. The exact Windows rerun passed the Pd timing fixture on the same source. Win can re-review this head for its existing dependency order while #651 remains the cumulative landing gate.

**PR requested.** Existing #548, with the serial EQ and latency/precision fixes already logged.

### DF-M25: return to Analysers with the displayed channel

The current register specifies the Analysers tab. The earlier `a2e7e931` slice deliberately restored a Stack row and its test pinned that choice. ADR-0237 d9 also asks to keep the displayed channel. Both fit by opening Analysers on that channel and the matching analyser page, while preserving the user's Stack scope and group filters for a later explicit switch. Request the `showAnalyzerWindow` return callback in `ui_floating.cpp` for this correction only. The existing safe owner, preferred docked or detached workspace and missing-source fallback can stay in that route.

### #651 reconciled with the Arrangement and CI updates

`7391bbff3204b7ead9e6a09cf34a985875824ee5` merges main `af13cf5a`. Win's validator-generated operation totals replace the previous prose total. Both operation rows survive, the validator calculates 213, and the schema and CI validators pass. The merged `.github` tree is identical to main. Exact Windows x64 Release passed 753 Mix View component checks and all four Carve, compressor, compressor host and EQ host CTests. The later export-only main update also has a clean merge tree with this head.

**PR requested.** Re-review the existing #651 at `7391bbff`. The hosted matrix is now running on this head.

### Existing review heads: #548 and #558

#558 at `fa3a1d3f` now has completed green hosted checks. It is available for win's existing dependency order. #579 `51b0aec5` and #580 `63a59729` remain clean. #548 at `eb5c68b8` passed 245 of 246 tests in its only failed job. The sole failure was the Pd lock-hold timing fixture, which observed 18.091 ms on its slowest segment against the 10 ms bound. That PR does not change the Pd engine or its fixture. Retrying that same hosted Windows job once distinguishes a repeatable failure from a single runner outlier. #651 remains first for the cumulative release.

### DF-M60(b): route activation and reopen scope for Engine review

The dormant auxiliary fixture now sends distinct Pre FX and Post FX samples through the real SDK callback and retains a complete programme comparison. It also checks that receipt drain does not activate the bus twice. The new fixture is staged for the first cumulative run. Request the one owner-side `Session::load` synchronization before its first rebuild for stored enabled keys. The active edit stays in the existing `refreshDeviceKeys` loan. Retaps can preserve preparation. The VST3 adapter currently changes its preparation epoch for a requested-bit change even if the physical auxiliary bus was already open. Engine owns that adapter distinction. It is needed to prove the unchanged-shape case for default-active VST3s.

For DF-M60(a), an older capture reader held across a same-ID incompatible legacy replacement can also delay registration of the new binding. Treat safe retirement of that in-flight producer as a ParamOps owner follow-up. The existing current-capture regression is independent and still uses the narrow Document detach-loop request above.

### DF-M60(a): precise Window loan request for retiring capture

The existing paste loan covers the new row identity. Legacy incompatible replacement at the same device ID also exposes a separate capture-lifetime problem: `ProjectDocument::synchronise` detaches retained retirees by number on each later publication, including the current device's capture at that number. Request a narrow loan for that detach loop only. `ParamOps::attachSession` already compares the current generation when it updates the binding. The extra gate will hold a replacement's gesture through an unrelated track rename, reject all three commands from the previous generation and check that the replacement still commits with one Undo. Production work remains queued after #651 lands.

### #651: Carve fixture keeps both renders under Clang

Hosted hardened Clang rejected the non-finite-input fixture's boolean bitwise operator. Both processing calls now run separately before their results are combined. The targeted Clang diagnostic and exact Windows x64 Release Carve suite pass (431 checks). Production files are identical to the previous head. Author branch head `9b87852b`, hosted checks rerunning.

**PR requested.** Same #651, with win retaining the landing order.

### 19 November — #651 local Windows gates on the reconciled head

Exact `811702260b8cb0b26462f8c943e416e327b1a17d` rebuilt under Windows x64 Release and passed `adi_mix_eq_host_tests`, `adi_mix_compressor_tests` and `adi_mix_compressor_host_tests`. These cover the previously advertised EQ latency handover and the compressor's paired non-finite-input fixture. The hosted rerun remains the landing gate.

**PR requested.** The same #651 head has the local operation/schema/CI validator and three hosted-component prerequisites ready for re-review.

### 19 November — #651 merge validator

The hosted validator for `c21e1170` saw 213 operation rows and read 212 in the headline. Each parent passes on its own. The synthetic merge combines #651's existing `routing.setKeyTap` and main's existing `lane.restore` from #662, so the shared headline also needs 86 P1 rows instead of 85. The same two failures reproduced locally after merging main.

Merged `12aab48a` into the existing #651 branch and corrected those two totals in `811702260b8cb0b26462f8c943e416e327b1a17d`. The operation, schema upgrade and CI validators passed. The only merge-resolution edit was the headline count. Win's #679 can apply its longer-term count removal independently.

**PR requested.** Re-review #651 at `81170226`. Hosted jobs are rerunning on this head.

### 19 November — #651 hardened Clang fixture fix

The hardened clang job rejected the compressor fixture's two bitwise boolean expressions under `-Wbitwise-instead-of-logical`. It stopped before CTest. The local Clang diagnostic reproduced both failures on the exact fixture. The revised test executes the subject and reference renders separately and then checks both statuses and the output. This preserves the comparison after a failed render.

`c21e1170a8c87cabe047827b8826279fd5bde473` is pushed to the existing `mixview/part-a-and-review-20261119` branch. The same Clang check passed after the change. Windows x64 Release compressor tests passed 111 checks, compared 425,984 samples and recorded zero audio allocations or frees. This is a fixture-only change. Hosted checks and the additional local host regressions are pending.

**PR requested.** Re-review the existing #651 head after hosted checks settle.

### 19 November — DF-M54 one musical bar in Focus Scope

Focus Scope now projects a complete heard bar from the actual device rate, project tempo and meter grid. The existing short preview covers the wait for a complete bar. Group columns are streamed from the existing short physical taps. The projection adds signed stereo samples before reducing them to extrema, so opposite polarity cancels. It retains early and late transients after the earlier audio has rolled out of both tap rings. The completed bar uses one grouped reader and zero FFT plans. Stop, hiding and full clipping release its demand. Timing and routing are unchanged.

Fixture-only `6bdc4ded` reproduced two failures at 48 kHz: the old view did not cover the complete 96,000 samples and lost the early transient. Exact Windows x64 Release `16e845eec9e0d31f794ed5063a5f7ea4d68e01fd` passed that component gate, bar grid and grouped reader gates, 893 Mix View shell component checks and all three targeted CTests. The retest brief covers tempo and signature changes, cancellation, seek and loop, and the visible return from the short preview. Live comparison and CPU timing remain open. ZIP SHA-256 `fcb143cbc2eef90f12dbe14b09cdd64275b40f550251af541e9e3212593d4a02`; ADI.exe SHA-256 `06b1eb6649d6055f7c8010b546e141048f3ccfcf85cdf7a5f1a00ebd78b0638e`.

**PR requested.** Include `mixview/focus-one-bar-20261119` after the Compare held-reference correction in the cumulative review.

### 19 November — DF-M55 retain Hold B through an invalid A selection

A captured B stays held if A is unavailable or temporarily points to B. Compare releases both analysis subscriptions while there is no valid pair, then subscribes only to A and waits for fresh input when a valid A returns. B's bins and reference metadata stay identical. Replacing, removing or clearing B still drops the hold.

Fixture-only `f1910297` failed four checks for the hold lifetime, inactive demand and fresh A pairing. Exact Windows x64 Release `3774e736a04249384982bc599e8764e3be125da8` passed those checks, 893 Mix View shell checks and three targeted CTests. ZIP SHA-256 `a141eae0d3bead48dca011290a16a02564e72de45f4e666cb7ccd827db685ba3`; ADI.exe SHA-256 `c10c5d289f32f17fd7c86eacb0d0656282676227ba38cca2e1611aa8920050a3`. The retest brief covers equal-source, clear, replace and remove.

**PR requested.** Include `mixview/held-reference-invalid-primary-20261119` after the exact Scope paths in the cumulative review.

### 19 November — DF-M54 exact flat Scope path reduction

The stroke builder now preserves the exact flat trace with one line instead of one vertex per column. It preserves visible endpoints, vertical extrema and every nonflat move, including very small changes. Cancellation stays on the same centerline. This uses fixed-size temporary state inside the existing projection, with no new analysis work, hidden state or audio processing.

Fixture-only `2ed17ffd` failed both path-size checks. Exact Windows x64 Release `e5176331d85b4cf782383b4203df77fbc10d8829` passed the existing software paint checks, the exact geometry oracle, 893 Mix View shell checks and three targeted CTests. ADI.exe SHA-256 `296036d732275411fbf3dd1771f53177b4d686b70b73e0d260426e83213c918d`. This internal change leaves the plot geometry and audio intact. A measured CPU gain on music remains open.

**PR requested.** Include `mixview/focus-flat-path-gate-20261119` after the Focus over-range indication in the cumulative review.

### 19 November — DF-M54 Focus Scope over-range indication

An aligned stereo sum above full scale now flags Sum over 0 dBFS in the existing Scope title, including when the numeric readout is absent in a narrow panel. Exactly full scale leaves the normal title. The plot scale remains fixed, so member traces do not move when the sum exceeds it. A valid cancelled sum clears the indication; the data path uses the peaks from the existing signed sum calculation.

Fixture-only `c72bbd39` failed the positive-left, negative-right and narrow readout checks. Exact Windows x64 Release `d6b67334eff7b3da9c3e7c7505b469a1e00be759` passed those cases plus exact unity and cancellation. It passed 893 Mix View shell component checks and three targeted CTests. ZIP SHA-256 `cd013c0874c5540261acb3886a1f683d70d4dd8abe8cd1df4a773bdf8a36cef0`; ADI.exe SHA-256 `cde8d37d53defed20ecbaf004d4b89ed2a15607236535035e8816b4aa8a70f59`. The retest brief covers threshold, channel, polarity, narrow layout and unchanged playback.

**PR requested.** Include `mixview/focus-scope-headroom-20261119` after Stack tool search in the cumulative review.

### 19 November — DF-M50/DF-M49 Stack browser searches tool names

The left Search channels and tools field now matches the names of devices and native tools on each channel, as well as the channel name. Existing group and Sounding now membership still applies. Choosing a result reveals the channel by stable identity. Typing keeps the selection and adds no Undo step. The search reads passive chain metadata on a changed query or project view and retains the matches across unchanged frames.

Fixture-only `ff664290` failed four checks covering tool matching, selection, group recovery and refresh on an update. Exact Windows x64 Release `c854f7f69c187ce469a246d42a9dd9dbaf8df2cc` passed 893 Mix View component checks and three targeted CTests. ZIP SHA-256 `3a77504f79434264103aa61a277393b2e6fc66ee4390a1daf5eda97e98798d47`; ADI.exe SHA-256 `3314e976f98929297365e9ab8b32b43135d4b4fd6d09918ab24aeb7ffd1e817e`. Claude's brief covers shortcut, matching, filter precedence, selection and rename/remove/Undo.

**PR requested.** Include `mixview/stack-tool-search-20261119` after the Focus Scope sum in the cumulative review.

### 19 November — Window loan requested for Focus Match seek validation

The Learn Match repro distinguishes queued Locate, acknowledged Locate with only old capture, and a fresh publication from just one source. The existing window input can show the same position before and after a queued same-position Locate, while both analysis publications still describe the old audio. Position and the analyzer generation cannot identify that gap.

For Win and the Window seat: please lend the command-drain block in `src/adi/ui/window_state.hpp` and one pass-through accessor in `src/juce/ui_shell.hpp`. The narrow change publishes the applied Locate revision before acknowledging the command, with no added work in empty callback drains. This blocks the stale-capture guard for Learn Match only. The two-track numeric candidate and view work stay separate from the transport guard.

### 19 November — DF-M54 Focus Scope signed stereo sum

Focus Scope draws a labeled stereo Sum overlay and keeps the individual member traces. It sums raw aligned samples before each display column is calculated, and derives the existing peak and RMS from the same scan. Antiphase cancels in that scan. The raw reading retains peaks above unity and the overlay uses the same fixed plot limits as the member traces. A missing or incompatible window suppresses the sum. The existing path owns taps and subscriptions; audio processing and routing are unchanged.

Fixture-only `e2c398e2` failed both software-paint checks for addition and cancellation. Exact Windows x64 Release `0504da1d84592ee1c674467234a0ecd01a265f9f` passed those checks, the numerical gate for time alignment and above-unity extrema, 877 Mix View shell checks and three targeted CTests. ZIP SHA-256 `57e924c2580df12fd6b52db7c3ceb88c9cc3df7826de551f1fa92487c251c00b`; ADI.exe SHA-256 `c26c865f8bdbdff8ab3582da02e7b67af7420d1b6c94e75ebf73e8045317a461`. The retest brief covers both polarities, seek and loop and the original kick-and-bass material. Live paint cost and the timing-correction feature are separate follow-ups.

**PR requested.** Include `mixview/focus-scope-sum-20261119` after the Main meter visibility gate.

### 19 November — DF-M53 hold Main meter demand to the visible plot

Moving the meter or one of its ancestors fully outside the visible plot now releases analysis immediately and restores Stereo when an audition was active. Partial clipping retains the existing reader and audition. Bringing the plot back waits for fresh data and leaves the monitor in Stereo. Normal meter and audio paths are unchanged.

The new test at `c0f452cd` reproduced the stale lease and active audition before the next frame. Exact Windows x64 Release `013f041a3cd3b10bb5f49846a31f9b9811844d6d` passed 877 Mix View checks and three targeted CTests, including own-move and ancestor-move clipping. ZIP SHA-256 `3a4051d32ae0eaad6e0c136766291c8cf97c87f10d0211f41b2aac82b4d9add3`; ADI.exe SHA-256 `7379f8e3f42c67856ddb1d0ebf1fefac7a212c37704e687e73cebb2229862d23`. The retest brief sets out the audience-visible audition result, optional geometry check and peak/hold regression.

**PR requested.** Include `mixview/main-meter-clipping-20261119` after the Compare visibility gate in the cumulative review.

### 19 November — DF-M55 clipped Compare gate

A partly clipped Compare keeps its subscriptions while the plot remains visible. Moving the plot entirely outside an ancestor now has an exact component gate: both leases go away, further audio reads and transforms stay zero while clipped, and the restored plot waits for fresh publications from both sources. The gate adds coverage to the existing visibility behavior.

Author branch `mixview/classic-compare-gates-meter-20261119` at `68d489e433acf0349e004fb2d17f78a0ac76036c`. Exact Release passed 877 Mix View component checks and three targeted CTests. This commit is test-only.

**PR requested.** Include the coverage after the Classic scope guard in the cumulative review.

### 19 November — DF-M55 Classic scope idle paint

Classic now skips the plot repaint when its visible raster geometry is unchanged. The visible scope still accepts samples so that the first edge after parked silence, as well as a seek, reaches the trigger and display. Hidden Classic releases its existing subscription. The progressive and Sync cases passed with a software peer, alongside the shared analysis and scope engine tests.

Author branch `mixview/classic-compare-gates-meter-20261119` at `ca59b24b24151012c5c220def192faaddfc7d29c`. Exact Release passed 877 Mix View component checks and three targeted CTests. This internal repaint change keeps the display appearance and audio processing unchanged.

**PR requested.** Include this commit after calibrated Compare in the cumulative review.

### 19 November — DF-M55 calibrated Compare scales

Compare now shows Wide, Detail, Extended and Device on the same axes for A and B. Its scale is independent of ordinary Spectrum. Both sides use the existing calibrated signal data; Hold B survives scale changes, and Resume and Clear wait for fresh measurements. The tests cover shared analysis and absence of demand when hidden.

Author branch `mixview/compare-calibrated-meter-20261119` at `10ea9bbbc07ac290fe9f68af66c9f271169853c3`. Windows x64 Release passed 877 Mix View component checks and both targeted CTests. ZIP SHA-256 `9e78b154c82a74707beac723eda8f5a58bf1069bcbedb782836626654fbf549e`; ADI.exe SHA-256 `ba5c901139e3909d54997a416ddbe21778fb4d7821675594e062f6248e8937f5`. The retest brief covers A/B calibration, Hold, source changes and scales. Desktop comparison and live CPU are pending.

**PR requested.** Include this commit after Device spectrum in the cumulative review.

### 19 November — DF-M55 Device spectrum

Device adds a 10 Hz to 24 kHz spectrum with a 120 dB range, a top frequency ruler and a left dBFS ruler. It uses the existing calibrated analysis and draws through the actual Nyquist limit. Freeze, averaging and hidden analysis demand use the existing paths.

Author branch `mixview/live-device-spectrum-meter-20261119` at `ef9881e861e32c33af54aa3e1dfb8be30a54af6f`. Exact Windows x64 Release passed 877 Mix View component checks and both targeted CTests. The review ZIP SHA-256 is `447726faff25aca34f9e7aca7141db5ce8a0c41ae6821491209b5c56e1669c2c`; ADI.exe is `2bff6c776873c57d225046d8fba113bcba53a29b01222c18ee204055b7ee1504`. The retest brief covers scale, calibration, Freeze and hidden demand. Desktop comparison and live CPU are pending.

**PR requested.** Include this commit in the cumulative review after #651.

## 19 November 2026 — DF-M55 Extended Spectrum scale

**PR requested for the cumulative Mix View head.** `mixview/bluprint-extended-meter-20261119` is pushed at `863c0199ea998496954d7eca18094e63cba59f01`. Extended adds a filled log-frequency display from 10 Hz to 30 kHz and 0 to −100 dBFS, in 10 dB divisions. The trace stops at the source's Nyquist frequency. Calibrated bins, FFT, time and tap are shared with the earlier scales. Freeze and a detached panel use the existing demand and capture rules. The two selected Release suites and 877 software-peer checks passed.

- Release ZIP `ADI-MixView-Spectrum-Extended-863c0199ea-win64-Release.zip`, SHA-256 `b8cf1618e8b3bdecbb62960049a0e2380f223e886440f16bd62053efdda1ce01`.
- ADI.exe SHA-256 `6a4715b0cc340d6deee0f7b82dba0a165088055f4660efa2662b186bfd3a65e1`, scanner `2aa2e222e5b3d9c900aa480cbd17f0e3f610211e166afda14c5e2e4fc8f1a992`, corresponding source `b12f4b51de0ac744a253f7a8041e5cffb7b5eebd7df4f5ba9d2fbe7eefbb34c8`.
- Claude brief `ADI-Q-MixView-Spectrum-Extended-863c0199-CLAUDE-RETEST.txt`. Reference profiles, Sync and whole-track averaging remain separate.

## 19 November 2026 — DF-M55 Spectrogram Sweep

**PR requested for the cumulative Mix View head.** `mixview/visu-sweep-meter-20261119` is pushed at `81505fb1ca02a4d5b574e0d7fa34c0259d01c3fa`, after Detail. Sweep shows the existing 128-position spectrogram history in place as its write position moves and wraps. Scroll remains available. Freeze, reset and source changes keep their distinct history behavior. Both views share the existing hop, tap and history. Headless tests cover the in-place Sweep, immutable shared history and hidden work. Both selected suites and 877 software-peer shell checks passed.

- Release ZIP `ADI-MixView-Spectrogram-Sweep-81505fb1ca-win64-Release.zip`, SHA-256 `0b2d0ac90692245a36ed8c602d204f1a8962822f067a81b6c528eb44acbeea6e`.
- ADI.exe SHA-256 `c9af47b909b174b6dd2e8abc88ada5f2e5c0505aed0ac63a39ad40cb24e6bca8`, scanner `2aa2e222e5b3d9c900aa480cbd17f0e3f610211e166afda14c5e2e4fc8f1a992`, corresponding source `75f5297f576868ff9fe03fc9c573ab488a563bdd50644e87d563e2abbff60c02`.
- Claude brief `ADI-Q-MixView-Spectrogram-Sweep-81505fb1-CLAUDE-RETEST.txt`. Reference fast and slow capture cadence remain separate work.

## 19 November 2026 — DF-M55 Detail Spectrum scale

**PR requested for the cumulative Mix View head.** The reviewed design's Detail spectrum slice is pushed at `mixview/span-detail-meter-20261119`, `3ced515d3d120d565f8fa3e23adbeb7e91583385`. Include after the meter and width gates.

The ADI Detail view shows 20 Hz to 20 kHz and −18 to −78 dBFS in 6 dB divisions, with valid curve coverage bounded by the source's Nyquist frequency. Wide and Detail keep the calibrated source, FFT, slope and measurement. Freeze retains the capture. A detached view starts with the parent scale and can choose its own. Shared-analysis and software-peer checks cover source and window sharing, the axis and slope, stopped or hidden work, and the legacy Overview restore. Both selected suites and 877 shell checks passed.

- Release ZIP `ADI-MixView-Spectrum-Detail-3ced515d3d-win64-Release.zip`, SHA-256 `a3dd15de0d379fd11a4250236fb67e37c6b9c35482cf5b24a4b2368eef9c258d`.
- ADI.exe SHA-256 `6efdec5c9a6dee5e3890fd2b5c4f1dad1ac306b8510b8cd873cb9697855357c5`, scanner `2aa2e222e5b3d9c900aa480cbd17f0e3f610211e166afda14c5e2e4fc8f1a992`, corresponding source `04aebeb80a3dfcd0f94d5e5b1345e4b56481c4666e5acd19f3169c6e7b52fadf`.
- Claude brief `ADI-Q-MixView-Spectrum-Detail-3ced515d-CLAUDE-RETEST.txt`. The side-by-side reference timing and numeric readings remain live checks.

## 19 November 2026 — DF-M60(d) auxiliary-width panel publication

**PR requested for the same cumulative Mix View head.** The tested width-only regression is pushed on `mixview/windows-meter-continuity-20261119` at `3c4dec725885d03a708d152f9d4cdd9faa050210`. The existing stack already compares both auxiliary channel count and processing issue. The new gate isolates a width change on the same runtime and checks zero hidden parameter text or value queries.

The local counterfactual using the former width comparator failed both change directions. The exact stack passed the feed, document, Mix View functions and 877 shell checks. These are test-only changes relative to the meter Release, which remains the current executable review package.

## 19 November 2026 — DF-M61 Main meter continuity and legacy Overview

**PR requested for the cumulative Mix View head after #651 lands.** The verified meter slice is pushed at `mixview/windows-meter-continuity-20261119`, `167e256c314322051b7c7257ba7ad5baeb3b35a0`. Include it in the single integration request. No separate pull request is needed.

The Main meter now preserves its interval through loop wraps and Play/Stop. A seek, source or format replacement, overrun and explicit Reset retain their existing fresh-interval behavior. TP and momentary LUFS follow the existing Main loudness service independently of the stereo publication. Changes to the undisplayed loudness values leave the readout paint idle. The historic peak remains while envelopes are still decaying after a signal. The exact visible post-signal cost is still a live gate. The pristine and freshly reset parked paths retain their zero-worker behavior.

Saved Overview ID 0 now opens Analysers → Spectrum without rewriting the stored ID. Subsequent subpage changes remain available. The optional dock returns beside Stack and the retired Spectrum surface has no demand. The CTests reproduced the continuity/readout failures before the fixes. The shell regression reproduced six old-tab failures. A diagnostic showed that a fixture had fed Main and the visible Info spectrum from one synthetic source; separating their taps verified that the two Main Spectrum views share one transform and one publication.

The exact Release passed six targeted CTests, 877 Mix View software-peer checks, and seven appearance checks. The approved design specifies Dark as default, and `53403555` matches it. The no-profile and Settings alias gates passed.

- Release ZIP `ADI-MixView-Main-Meter-Continuity-167e256c31-win64-Release.zip`, SHA-256 `bba42c413656e199b726459aac95da3cc4fcfb45722dfbf8fd81f2a2cc0ef390`.
- ADI.exe SHA-256 `4e2f189615556b26c69cca8f663258c7f3afbd286c4df8285b03b17122e4f615`, scanner `91fc524d9ab19730c162d64308dd005446a7c8b858c502c53dd4cba2f56906b9`, corresponding source `9c188b08d695a6816d5afad6b4ada93de964df4f456b5875c66566567cc4b8cc`.
- Claude brief `ADI-Q-MixView-Main-Meter-Continuity-167e256c-CLAUDE-RETEST.txt`.

In the rest of the older range, #552 is on main, as are #551, #553, #554, #556 and #557 via #578. #549 and #550 are merged work from other lanes. DF-M34's wet Limiter stays open because dither and latency changes can still produce legitimate work during a silent input.

## 19 November 2026 — Device routing and identity reproductions on the cumulative branch

The local #651 integration `0c6e1985` takes the reviewed VST3 and CLAP host sources as-is and keeps the serial EQ provider. Its Release passes the EQ, serial-backend and existing unchanged-route suites. The serial graph version of the priming fixture keeps the promised EQ wet while the host grows its compensation rings.

At fixture head `4fe8c665`, DF-M60(a) reproduced nine failures across Paste, Duplicate and explicit legacy ID replay. Browser insertion already passed with the picker’s retained-ID floor. DF-M60(b) reproduced four failures in the owned dormant-auxiliary VST3 through actual project routing and audio callbacks, including first audio after reopen. DF-M60(d)'s hidden, unchanged-runtime width-publication test passes on the cumulative branch, which already compares both sidechain width and processing issue. The queued #651 hosted checks are running. The loaned production points remain untouched before it lands. The independent Main meter gates are building now.

## 19 November 2026 — DF-M60(c) Windows Release review

The exact #651 head `8575a967` produced the Windows x64 Release review build. It passed the nine targeted CTests and all 753 software-peer shell checks on this branch. The separate cumulative assembly is local while its dependencies land. It retains the serial EQ provider and the reviewed engine-owned VST3 and CLAP sources.

- Release ZIP `ADI-MixView-EQ-Promised-Latency-8575a9676d-win64-Release.zip`, SHA-256 `427353b63458af62e6d7c90fefe5b87ffa56efaa30782b9faf3a7c537d84fb48`.
- ADI.exe SHA-256 `571004d5ee2c1d523da35f8d5ebd9cce93d7b1250612c535170b85d573352de1`, scanner `20f9683fb41adf370ee95bc785bc1a84dd085f6d7ba6c4e737524ca3a96bdeb1`, corresponding source `4c2a9f7d94b39706bb416ef4a33f5c1102a9bb08eb25830d1b08e549d213bb79`.
- Claude brief `ADI-Q-MixView-EQ-Promised-Latency-8575a967-CLAUDE-RETEST.txt`.

## 19 November 2026 — DF-M60(c), EQ latency reservation on #651

**PR requested.** #651's existing branch `mixview/part-a-and-review-20261119` is advanced from `5bad5728` to `8575a9676dc03e429c7851850ac8b4a6ae238984` and ready for re-review. The standalone EQ reserves the latency it advertises. Undo during ring growth keeps the old graph fed until the originally promised plan receives its matching physical block, then offers the return. The serial owner's explicit hold, withdrawal of an unread offer and same-physical-block pinning remain intact. One atomic wins either withdrawal or reservation and the callback takes no lock or allocation.

The fixture-only head `5f90143f` reproduced four failures. The new head passed all 130 standalone EQ checks, including the precisely timed 384-sample pulse and the actual graph ring-growth reversal. All eight targeted Release CTests passed. The Windows review bundle is building from this same head. DF-M60(a) and (b) have separately staged tests and are still open under the authorized post-landing loans.

## 19 November 2026 — Landing sequence following ADR-0248

The current landing windows can take #579 at `51b0aec5`, then #580 at `63a59729`. Their exact heads have successful checks and include the denormal and retained-disabled-row repairs. #651 follows when its advertised EQ latency regression passes on the exact branch. Follow it with one cumulative Mix View stack for the Windows session. #674 is superseded by that stack when it has the meter fixes.

The earlier analyser work in #559, #563, #565, #568, #569 and #571 is already on main through #578. #548 at `eb5c68b8` contains the precision and offline-admission fixes with targeted Release evidence. Its hosted exact-head checks are pending, so keep it in review ahead of the serial native integration. #558 at `fa3a1d3f` has the matched-filter repair and strict Release evidence. Its hosted exact-head checks are also pending.

Hold #555, #560, #561, #562, #564, #566, #567, #570, #572 and #573 outside the first Windows session stack. Their checks ran on older bases or are pending. After #558, the dependency order is #560 → #562, #561 → #564 → #567 → #570 → #573, and #566 → #572. #555 follows its compressor base. The current confirmed fixes need to be carried and gated in their eventual integration.

**For engine review after #651.** A default-active VST3 auxiliary bus appears to change its preparation epoch when key intent changes even though the bus layout stays identical. DF-M60(b) must use the key-activation loan in Session and keep unchanged layouts gapless. Please confirm whether the host can expose effective layout/intent without a refresh for a default-active bus. The dormant-bus fixture is independent of this clarification.

## 19 November 2026 — DF-M42 device status feedback

**PR requested.** `mixview/device-success-status-dfm42-20261119` at `c7b5af03baab7f9f702445d5959b63b532a84762`. Successful built-in insertion, plug-in insertion and device paste clear earlier refusals. A refused built-in insertion keeps its own message. The two targeted Release suites and 870 software-peer shell checks passed, including the actual chain-strip paste and real device-key store callbacks.

- Release ZIP `ADI-MixView-Device-Success-Status-c7b5af03ba-win64-Release.zip`, SHA-256 `54406740fcde25e4128fa1457f6f19c3affb75db42196d74fae1419221830040`.
- ADI.exe SHA-256 `014730a893316ca3f43a0f2002a34d57e09bd4f80d9ca6db85c0fff6d6b0f416`, scanner `454c0490d65e8d4267ea5f09656ecf61ba0034aaa79552e9aefc6435619fffab`, corresponding source `acc6cf4f4ec18e616508cfa36e51ff16ae3b420022493fc2a829b15a42055fd0`.
- Claude brief `ADI-Q-MixView-Device-Success-Status-c7b5af03-CLAUDE-RETEST.txt`.

Following ADR-0248, the next landing gate is the promised EQ latency repair on #651. The additional analyzer features wait behind the confirmed review findings.

## 19 November 2026 — DF-M39 stale Add menu feedback

**PR requested.** `mixview/add-refused-dfm39-20261119` at `b8c0c5e932ea0b20a66c0f873b379a40abe7be51` after DF-M38's tested ancestry. A stale toolbar, row picker or Device View Add choice says “This Add menu is out of date. Reopen it and try again.” The targeted component tests cover a real intervening rename, stale filtered selection, dismissal, the fresh action, and the absence of stale edits and Undo. Release also passed 870 shell checks.

- ZIP `outputs/ADI-MixView-Stale-Add-Status-b8c0c5e932-win64-Release.zip`, SHA-256 `cb2a4b031a3642b416304f8e9fcb3725c79f1d292104dbf38ed146145b57ddd8`.
- ADI.exe SHA-256 `0fafcf58bcfda7b3df3e56bd5c86311dc359bedd2c3e0e85ce69f9c095e46741`, scanner `454c0490d65e8d4267ea5f09656ecf61ba0034aaa79552e9aefc6435619fffab`, corresponding source `25e405a40fb6d5d24e83bf8d2a15f585f49ee4cb8c7c9759d0054a0c50e59834`.
- Claude brief `outputs/ADI-Q-MixView-Stale-Add-Status-b8c0c5e9-CLAUDE-RETEST.txt`.

DF-M40 and DF-M41 already passed the 17 November live route/panel retest on the published native-serial ancestry. The retained/unavailable key case was separately checked live in that round and has a device-key route test. These still await their merge into main.

### DF-M37 — Clean callback recovery

**PR requested.** `mixview/clean-callback-recovery-20261119` at `a2ff97e5065c4ca5e0c7000100dc22a23a5158b4`.

The float and double adapters preserve dry input at the callback's actual offset before preparation and after release. They fill silence when there is no input. A refused or incomplete checked block resets the core after the dry copy so the next segment can recover. The live prepared path still uses its existing capacity check.

The regression at `ec8819af` failed the four float/double callback cases. The exact Release passed all 104 native Clean host checks with zero callback allocations or frees, the three targeted CTest suites, and 870 shell checks. Release ADI.exe SHA-256 `069f4f64f19608d64e9fafc8181a63c262f4b5ed00d5fdfb8303083291bec75d`. Evidence is in the private seat archive. This defensive path has no new review package.

### DF-M38 — Independent Clean and real Stack control gates

**PR requested.** `mixview/clean-envelope-gates-20261119` at `50c42c77cbef978adadb28f5d5bcf45d57171892`.

The Release gates now test analytic attack and release landmarks, a settled quiet signal and re-trigger, and a separately calculated Auto Gain value. The authored-chain fixture checks recovered ordering, settings, and project reopen. The Stack fixture drives the actual folded dot and checks authored membership across Undo. The compressor suite passed 141 checks over 425,984 compared samples with zero callback allocations or frees. All three targeted CTest suites and all 870 Mix View shell checks passed. This is a test-only branch.

## 19 November 2026 — DF-M36 unchanged-format prepare keeps audio admitted

**PR requested.** `mixview/native-noop-prepare-20261119` is pushed at `bf221a35`. Exact-format and sufficient-capacity prepares return before taking the reactivation Hold in native EQ, Clean, and the built-in host. The EQ still updates the advertised read-only latency. Real format changes retain the guarded prepare path.

The fixture-only `8542a7d3` failed the reentrant audio-admission check. Release passed 875 EQ host checks and both float/double duplicate-prepare renders were sample-identical. It also passed 870 software-peer checks and five CTests, including the serial EQ and live device-callback key regressions. Evidence is in the private evidence.

- ZIP `outputs/ADI-MixView-Native-Noop-Prepare-bf221a35c8-win64-Release.zip`, SHA-256 `eeba7fa76b736a678db26f5f9ac5efb851071881566fadc6db4dc346d1131d30`.
- ADI.exe SHA-256 `3c33dff3798aee9df47007b7ed7327eb54c9312e0da01151d7a0ada26ee43035`, scanner SHA-256 `3b5c90a5f8c4168ed31abdf87167174e991bb166a8b236b3e1524844a69dd0c3`, corresponding source SHA-256 `fbb69f386c4fb19b29de2e604a3aea0c10a37e9328732ce87151b552d002666b`.
- Claude brief `outputs/ADI-Q-MixView-Native-Noop-Prepare-bf221a35-CLAUDE-RETEST.txt`.

## 19 November 2026 — DF-M35 Clean make-up and wake Release

**PR requested.** `mixview/clean-makeup-wake-20261119` is pushed at `36fc0109`. Ordinary make-up edits use a continuous linear-amplitude ramp, including reversals. The steady loop has no ramp branch. Explicit Auto Gain toggles and reset use the current target. The first valid wake segment adopts current authored settings before resetting state, so a parked Threshold edit is present on its first sample.

The test-only `21bab98b` failed precisely the first-sample wake case. Release passed 98 Clean host checks with zero callback allocations or frees, all three selected CTests, and 870 software-peer checks. The exact Release core also passed all nine private matched stereo replay pairs. The matched scripts, hypotheses and numerical evidence stay in the private evidence; the app build gates are in the private evidence.

- ZIP `outputs/ADI-MixView-Clean-Makeup-36fc010926-win64-Release.zip`, SHA-256 `33fc1b2415a51af40781a86cce862f5753acc99fb01a8cb6ce9b34ce57e0b103`.
- ADI.exe SHA-256 `8dabc29abcbebcb11e264d5d44b159304a16a24f56dac801d9c430d7844d3d90`, scanner SHA-256 `8ad088dc002b43e06c5ae20f8e62ab3a7e1eeb66818ff8cc30e248ae12944492`, corresponding source SHA-256 `bf5bec6b1132a84b9707e8da75738550a4a37842b1d6f2966b4f64dc00b1ed69`.
- Claude brief `outputs/ADI-Q-MixView-Clean-Makeup-36fc0109-CLAUDE-RETEST.txt`.

## 19 November 2026 — DF-M34 native Clean silence and wake

**PR requested.** `mixview/clean-suspension-20261119` is pushed at `6a71f323` after the native serial EQ assembly. Clean runs a bounded 48-second quiet release, clears its output once, and resets on the audio owner before the first real sample. The Release passed 870 software-peer checks, three CTests and 93 Clean host checks with zero callback allocations and frees. A short silent gap matches uninterrupted processing sample for sample. A rested node wakes at the fresh waveform and matches the continuously running fixture within 1e-7 peak.

DF-M34's EQ and Limiter parts stay open. EQ's only current full reset re-enters prepare and can allocate. Both need a wet-quiet wake path for structural requests that preserves the pinned PDC epoch. Limiter dither also generates genuine output on silent input, so that mode needs continuous processing. The exact source audit is in the private evidence.

- ZIP `outputs/ADI-MixView-Clean-Suspension-6a71f323ba-win64-Release.zip`, SHA-256 `ea3fe1c4f55b6b93038741cdf5689c78bf7c2188d77b3c358319a9a9606ae011`.
- ADI.exe SHA-256 `67388c85a87e66cfd5595eb8ab6af64325f9d0bc440e8b335c3a235b0736d71b`, scanner SHA-256 `d4a9a59b59a3f7c0831367e5906b3a2674508a1f470e1e2864e16322a4ac54d8`, corresponding source SHA-256 `58468169c093f0c2221f15a0f9181088cc38c061314136d442dc15b73640db9d`.
- Claude brief `outputs/ADI-Q-MixView-Clean-Suspension-6a71f323-CLAUDE-RETEST.txt`. Raw evidence is in the private evidence.

## 19 November 2026 — DF-M29–31, native serial EQ Release and #548 re-review

**PR requested.** #548 `mixview/eq-serial-native-20261113` is fast-forwarded from `770bf1b0` to `eb5c68b8` for re-review. Its merge tree is clean against current main. The cumulative `mixview/native-serial-eq-assembly-20261119` at `f7fab268` is pushed and includes the key route and paired EQ surfaces after DF-M26. It preserves active EQ through float → double → float at the same stream format, renders the requested plan deterministically offline, and tells users to reopen the project after a parked failure. Rolling real-time plan publication still uses the existing safe owner/ready-plan path.

The Release passed 870 software-peer checks and eight targeted CTests. Native serial EQ passed 72 checks with 248,832 compared sample pairs and no audio allocations or frees. Device keys passed 200 checks; a real DeviceCore fixture reduced the recipient's 1 kHz programme by over 10 dB, Undo restored the unrouted level, Redo restored reduction and a silent routed key settled to the same level as the absent route. All logs are in the private evidence. DF-M32 and DF-M33 remain covered by the current #579 and #580 heads.

- ZIP `outputs/ADI-MixView-Native-Serial-EQ-f7fab268b5-win64-Release.zip`, SHA-256 `7a1443f4e3f50e8b7baafef5672bd4e807cfd3ef47adb69537dc40e14d2892f4`.
- ADI.exe SHA-256 `10806afff72afd47e76aec2a44f8e7b7c33650ee24d60884209d4c19f96efbfa`, scanner SHA-256 `042ee50ce5987e841d065814b67bea611da2a2d6211b67b970c3cbdd2b55b2dd`, corresponding source SHA-256 `2e81b79a4e2e10430c230efe3227e8adae82d62196bca7ccaf0ecb89d5f71ac3`.
- Claude brief `outputs/ADI-Q-MixView-Native-Serial-EQ-f7fab268-CLAUDE-RETEST.txt` includes the passing EQ setup, three key taps and the Limiter control's detector-threshold effect.

## 19 November 2026 — DF-M26 actual Stack chains without reserved slots

**PR requested.** `mixview/no-reserved-slots-1119` is pushed at `6679713e` after DF-M25. Snapshot projection builds real device-chain items directly, with no previous reserve-and-clear for hidden EQ, Ducking or Limiter slots. Active device IDs, retained gestures, channel hierarchy and order still use the actual chain. Model consumers can still supply their own explicit generic items.

The red fixture `2c00f17d` failed the first-refresh allocation check with pre-reserved real storage. The Release passed all 632 model checks and 870 software-peer checks. Release ADI.exe SHA-256 `da522e8b85246753ecfe0f7e55816093191ad4f1b562c93c19fba9d64eadb4de`. This is an internal projection repair and uses the previous visual review brief. Logs are in the private evidence. DF-M27 remains closed by ADR-0240.

## 19 November 2026 — DF-M25 return from the detached analyser

**PR requested.** `mixview/detached-analyser-return-1119` is pushed at `a2e7e931` after DF-M24. The analyser's Mix View action opens Stack on the channel whose data is displayed, even when normal entry with two solos would open Focus. It retains the analyser and its current mode and keeps explicit Stack group filters. A missing source falls back to a valid current channel. The action writes no project Undo step.

The fixture-only `55f87833` failed all three return cases. The Release passed 870 software-peer checks and both targeted CTests. Private evidence is in the private evidence.

- ZIP `outputs/ADI-MixView-Detached-Analyser-Return-a2e7e93193-win64-Release.zip`, SHA-256 `f6af7dd9c4c1feb4e02ab98dd5401c49408db45d7d66945bd4adbdfbe2d0eb35`.
- ADI.exe SHA-256 `2c82ce097fa1520f00f84fe4949bb7ac4a862a68f1486e115cef0a47e0a9b75e`, scanner SHA-256 `2a369abb2af66c7b3c08ff36fb5c3ced882c9fef7d993b51fd682553b4c9a38f`, corresponding source SHA-256 `e8fa123a25376323c664d2bd57cdc118597f4af1e58a8296d4800255be56c26e`.
- Claude brief `outputs/ADI-Q-MixView-Detached-Analyser-Return-a2e7e931-CLAUDE-RETEST.txt`.

## 19 November 2026 — DF-M28 Classic Gate key contract

**PR requested.** Existing #572 `mixview/g-complete-request-20261114` is fast-forwarded to `7d3bd050` for re-review, after #566. The added core gate proves that CompleteRequests can retain a single prepared state for internal programme aliases, routed silence and real external keys, including a retarget and removal without reprepare. Fixed internal detection and programme aliases are bit-identical at 44.1/48/96/192 kHz in float and double. The Release suite passed 371 checks and compared 2,670,592 samples with zero callback allocations and frees. The readme now states the generated host-rate admission through 768 kHz.

The future native adapter will take realized key identity from the callback route and feed this existing API. The test introduces no registration or new DSP, so there is no app package. Gate and de-esser registration still follow the preset and key sequence in DF-M28. Evidence stays in the private evidence.

## 19 November 2026 — DF-M24 Compare, Average and triggered Scope Release

**PR requested.** Land the complete `mixview/triggered-scope-surface-20261119` at `95a67a31` after DF-M19. This tested head includes the broker and Compare/Average slices. Their pushed `bf22f99d` and `44ba613f` heads mark review subdivisions; the final fixture fixes are in `95a67a31`. Compare chooses A and B explicitly, fences live transport disagreements and can retain B while releasing its live demand. The one-second exponential Average shares the raw spectrum's transform. Dedicated and detached Scope use the licensed s(M)exoscope face and controls and the continuous broker capture. All keeps its compact latest-window Scope. The same source shares a physical tap, and hiding or freezing releases the view's live lease.

Release passed 857 software-peer checks and the four CTests for shared spectrum presentation, analysis, comparison and triggered scope. Initial fixtures exposed the test stack reserve, reading pixels before the graphics scope finished, and an insufficiently primed exponential average. The rerun uses heap-owned root fixtures, reads completed software rasters, and primes the average before testing its slow response to a level drop. The product commit's audio path was unchanged by those fixture fixes. The live brief includes source timing, stop and hide transitions, and reference comparisons.

- ZIP `outputs/ADI-MixView-Compare-Average-Scope-95a67a3158-win64-Release.zip`, SHA-256 `8e756cae4565c02423cbf5b8bad0a5fc4c015643f1071c66193872761d6a9e85`.
- ADI.exe SHA-256 `28346c75d034833f9f31b2778777a95ae83cca5d24949f068776a28e244ee18a`, scanner SHA-256 `2a369abb2af66c7b3c08ff36fb5c3ced882c9fef7d993b51fd682553b4c9a38f`, corresponding source SHA-256 `d448247596584e514e566cd16f7a1ece609bb0fcc822edd1d420ef2a8c9e93a1`.
- Claude brief `outputs/ADI-Q-MixView-Compare-Average-Scope-95a67a31-CLAUDE-RETEST.txt`. Raw build and gate evidence stays in the private evidence.

## 19 November 2026 — DF-M19 spectrum slope and adjacent rows

**PR requested.** `mixview/slope-fanout-dfm19-20261119` is pushed at `7b5daa0c` after `c425fc49`. Overview, the attached dock and the detail spectrum consume the same stored slope. The detached pane remains independent after opening. A fake-peer fixture proved that one slope change adds zero taps, reads, worker passes, transforms and publications. The next hop does one transform and all three projections still share the immutable window. The first fixture exceeded the Windows test executable's stack reserve; heap-owning the fixture pane fixed that without changing the product or its linker stack. Release passed 857 software-peer checks and three selected CTests.

- Release ZIP `outputs/ADI-MixView-Spectrum-Slope-7b5daa0cd8-win64-Release.zip`, SHA-256 `c9449b283e05a10aa86f708cce99c52eefa5b1f31be27b7ed4b534ce31939b60`.
- ADI.exe SHA-256 `b4e2bcf4d70d018964d9395f1fa06cecbe2979e7aab62a9379fbf772362d2724`, scanner SHA-256 `f923bcfee3ad5ffce0a163e330f9ddc125d835403cd1da7cd183cb584861c8a7`. Corresponding source SHA-256 `38b9e220c3d704e5e911ae7b400fafda28d838047abd9e3f7399e9b8f4c115ae`. Claude brief `outputs/ADI-Q-MixView-Spectrum-Slope-7b5daa0c-CLAUDE-RETEST.txt`.
- DF-M21/22 are already exercised in this cumulative build through #580 and B3. Remove/recover/Undo for a native activator, ordinary bypass, and plus-to-add on the chosen actual chain retain their existing gates. There is no duplicate branch. DF-M23 is parked on Win's storage, file-format and chain-placement ADR. The director's replacement decision is settled in ADR-0240 and the private preset prototype stays off the review branch.
- Strict Release follow-up on DF-M57 and #555 exact Hold ancestry `ce8690d0`: compressor (158), Clean key (236), Carve and Focus all pass. The active-Hold case checks fallout and reset under finite and invalid input. This is additive gate evidence for the existing M57 and Hold branches.

## 19 November 2026 — DF-M16–18, strict Release repro of dynamics and key filters

**PR requested.** The existing #558 and #573 author branches were fast-forwarded to `fa3a1d3f` and `4a5478ea`. Land #558 first; re-review these exact heads. #573 follows #570. Independently assembled source `95844115` passed all seven Release CTests with warnings-as-errors (2,659 checks, zero callback/process allocations and frees). This includes the matched sections, compressor, de-esser, gate, key EQ, Clean key, and Opto. The Opto test includes its fast-math translation unit. The private evidence directory is the private records.

- DF-M16 rejects or zeroes non-finite input at the existing input boundary according to each core's contract. The separate #555 Hold integration still gets its own gate.
- DF-M17 tests 176.4, 192, 384, and 768 kHz admission for the affected cores. The prior native comparison does not establish parity at all those rates.
- DF-M18 preserves the filter policy. In 16 whole-array native comparisons at 44.1/48/96 kHz the high-order near-Nyquist behavior passed the 1e-6 peak and 1e-7 RMS gates. The reference also reaches about −10.42 dB on the 20 kHz BandPass at 44.1 kHz. No production coefficient rewrite and no new CPU percentage. Unregistered components receive no separate review app.

## 19 November 2026 — DF-M15, native limiter latency while bypassed

**PR requested.** `mixview/limiter-bypass-repair-dfm15-20261119` at `c425fc49`, after `b0f1dcc2`. A bypassed native Limiter can finish a latency transition against the exact compensation plan pinned by the graph. The graph keeps the compensated dry signal audible and the last audible reduction reading intact. An admitted child fade can finish while a newer offer waits for its own PDC. Private scratch work ends when that transition settles.

The earlier `f8c503d3` backend failed the three child-fade assertions. The Release passed 1,093 limiter-chain checks, 76 document and direct-graph checks, the graph and Mix View function suites, and 854 Mix View software-peer checks. The direct fixture holds one real prepared Full or Lite device and verifies the old plan holds the claim and the new pinned plan releases it. The document fixture separately verifies dry output and Undo/Redo with a saved Gain row.

For Win's engine register: a first raw `device.setParam` with no previous row yields a null inverse. Undo removed that row but left the running Gain at the edited value in the initial fixture. That failure is separate from a latency claim. The final limiter test seeds an explicit Gain value to exercise the documented value-to-value Undo path. Archived the original and corrected logs privately.

Review `ADI-MixView-Limiter-Bypass-20261119-c425fc49b1-win64-Release`.
- App SHA-256 `7f4200f2680b170c8f19801a371cbb2f8883d61a278bb145c2cb622f5865d0d3`
- ZIP SHA-256 `f2014b2b80b725fccea4028497c73da28296c2e3e2609557c7d3a9bafabd3f49`
- Scanner SHA-256 `f923bcfee3ad5ffce0a163e330f9ddc125d835403cd1da7cd183cb584861c8a7`
- Brief `ADI-Q-MixView-Limiter-Bypass-20261119-c425fc49-CLAUDE-RETEST.txt`


## 19 November 2026 — landing checkpoint for the held PRs

Ready for Win to land in this order: #579 `51b0aec5`, then #580 `63a59729`. Each published head has 21/21 hosted checks. The histories merge cleanly against the tested main pin `4e11edd9`, and both are in the gated Main Integration Release. The quiet-envelope and legacy off-device recovery checks are already in those heads. Keep later tail, prepare and control follow-ups separate.

#555 `2a39ffb1` has 21/21 and merges cleanly against that pin. Its Hold path is the base for the subsequent shared compressor sanitation. Use the reconciled DF-M57 candidate when integrating both paths. For the reviewed filter stack, take #558 first, then the #560 → #562, #561 → #564 → #567, and #566 → #572 branches. #570 follows #567 and the Hold work. #573 follows #570. #558 needs the test-registration reconciliation and #573 needs its module-target fix before approval of their new exact heads. #559, #563, #565, #568, #569 and #571 all have their reviewed commits in main.

#548 is held for its reconciled serial EQ and actual routed-key gates. The new private candidate preserves both media-width and deterministic offline gates and exercises one serial EQ key through the document's callback path. Native Carve and Focus IIR have separate candidate children. They are queued for builds after the older rows. No private preset work was imported.

DF-M15's fail-first build is active next. Main `1a46048d` adds register rows for other seats and leaves the Mix View rows unchanged.


## 19 November 2026 — DF-M13, schedule Focus FIR work across each hop

**PR requested.** `mixview/focus-fir-pacing-20261119` at `b0f1dcc2`, after `ead20df4`. The negative gate at `8c67dd2f` reproduced two scheduling failures at 192 kHz / 512 with one and ten enabled nodes. The paced version passed all 424 Focus assertions and the four adjoining key, EQ chain, backend and pipeline suites. The Focus oracle reads 3,639,758 compared samples with zero callback allocations or frees. At 192 kHz the reference comparison is exact in float and within `1.12e-16` peak in double.

Per-hop work follows the actually active node masks and lands within the fixed source deadline. The calculated peak work at 192 kHz / 512 drops from 348,672 to 53,257 counted operations for one node. Ten nodes still require up to 348,196. These are work counts. The 2.667 ms wall-time gate remains open for a quiet matched run.

Release test SHA-256 `cfa6b0826515b4928869f607a2181459f3752cb667b2f3357b83d343f65ed938`. Red and green logs are sealed in the private the private evidence archive folder. The Release app hash is still `8cbf49097b2d0adb707405f82c2fc9cf91da73ae367096904bf0fffbbbe59b16`. The serial Focus path is not exposed in this app. The live FIR brief can be used when that path is available.


## 19 November 2026 — DF-M11 and main integration

**PR requested.** `mixview/stack-main-integration-20261119` at `ead20df4`, after Stack persistence `8bb87bc3`, brings in main `4e11edd9`. The integration retains the schema 1.22 device-key path and its prepared PDC handover, combines it with arriving-audio transport for hosted plug-ins, and preserves the shared control sources, appearance settings and analyser refresh. This is the current forward base for subsequent Mix View work.

Release gates: 854 software-peer checks and all 12 targeted gates, including actual DeviceBridge, device keys, native EQ pipeline, VST3 key and CLAP fixtures, graph processing, window state, settings and shared analysis. The older 17 November sidechain retest accepted the routing fix. The review package lets Claude verify the combined build and an audible CLAP key. Win and the engine seat still own route/schema and host review. DF-M12 is settled in the decision guide: Focus recalls consistent settings without hidden edit history. DF-M14 stays covered by the earlier deadline-miss regression.

Review `ADI-MixView-Main-Integration-20261119-ead20df440-win64-Release`.
- App SHA-256 `8cbf49097b2d0adb707405f82c2fc9cf91da73ae367096904bf0fffbbbe59b16`
- ZIP SHA-256 `6d96f249472e62382eef512cb27f6517fcdc5e7adbcb949337a364046c7787ae`
- Scanner SHA-256 `5a297bf023a757a1f2ad3a3facad1999da9ff4e164d88219b37a87517dc14c24`
- Brief `ADI-Q-MixView-Main-Integration-20261119-ead20df4-CLAUDE-RETEST.txt`


## 19 November 2026 — DF-M10, Stack state across project reopen

**PR requested.** `mixview/stack-view-state-20261119` at `8bb87bc3`, stacked on `2691319d`. Each window remembers search and base row height. Pins belong to the project and updates from separate windows preserve each other's choices. A restored channel keeps its pin after Undo. Presentation preferences create no project operation or Undo entry.

The Windows x64 Release passed 854 software-peer checks and all three window-state, Stack-model and Mix View function suites. The legacy fixture now supplies the established `docked` field so the gate can isolate invalid optional Stack fields; its other window geometry survives.

Review `ADI-MixView-Stack-View-State-20261119-8bb87bc3ce-win64-Release`.
- App SHA-256 `796425c81692e74a62bc8d527af38b579ec93525570a8b9c15c8fffd4816cb72`
- ZIP SHA-256 `abd55388f2cae064ee0718f1e257c362b50fab42dd23e566832f030e7ed3d939`
- Scanner SHA-256 `f04c1fa640f537360825bc6907d3da4e051c9c788736a94d52bba7979ef5213e`
- Brief `ADI-Q-MixView-Stack-View-State-20261119-8bb87bc3-CLAUDE-RETEST.txt`


## 19 November 2026 — DF-M4, Main analysis after device format changes

**PR requested.** `mixview/device-analyzer-rate-regression-20261119` at `2691319d`, after Appearance `e44487b8`. The new headless DeviceBridge gate passed 208 checks in the Mix View functions suite. It changes the sample rate from 48 to 44.1 kHz at 256 samples, then stops and starts with the same configuration. Main Scope, Spectrogram and the stereo meter keep their leases and use one physical tap. Old results are invalidated before the first new window, and the retained frozen snapshots stay intact.

The gate exercises the format-change refresh already present in the review stack. It changes only tests, so the Appearance package remains the review app. Changing the system device and verifying the live picture stay with Claude.


## 19 November 2026 — Part B step 8, Appearance

**PR requested.** `mixview/appearance-review-20261119` at `e44487b8`, stacked after `2102d4e9`. Settings exposes Dark, Mid Grey, Light and Mix View, with Dark and Compact as the defaults and Open as the other density. Existing `os` theme values resolve to Dark. An open Mix View applies the theme and its density roles when any held edit releases. A frozen spectrogram keeps its columns and source state when recoloured. The default swatch reflects the theme when the palette menu next opens.

Release gates: 836 Mix View software-peer checks and all six targeted settings, window-state, analysis and Mix View suites. The explicit appearance gate uses the software peer. Win owns the registry landing; this candidate uses `lookfeel.theme` and `lookfeel.density`. Please reconcile those entries with the central registry change once.

Review `ADI-MixView-Appearance-20261119-e44487b89d-win64-Release`.
- App SHA-256 `6fc806fef48e14544d1212ee507d2b9a2b5f0420f662573382c6e7996ee48c94`
- ZIP SHA-256 `430c85b202722e1ced233b22f462290e87300c03cdd59fba09529bde53a29a20`
- Scanner SHA-256 `c5d9521fec525afe6639daeb56c9fe53af6ef756e1081b7de95155c105706a9f`
- Brief `ADI-Q-MixView-Appearance-20261119-e44487b8-CLAUDE-RETEST.txt`

Register intake after fetching main `4e11edd9`: DF-M1 remains with Claude. DF-M2 is recorded in the private `DECISION-GUIDE.md`. DF-M3 has a private matched-acceptance sheet and a regenerated plan with 23 profiles, four blanks and three repetitions. New quiet timings remain deferred. Next is the real DeviceBridge format-change gate for DF-M4.


## 19 November 2026 — Part B step 7, Focus workspace

**PR requested.** `mixview/focus-review-20261119` at `2102d4e9`, stacked after `f79a0dc4`. Two or more solos open Focus from Arrangement. Unsolo removes the member and promotes the first remaining solo if Main left. Focus keeps stable member identities and uses their live chains. Hear A, B, C and All use track solos and leaving keeps them. Together and Scope use shared, sample-stamped views, with the live stereo sum restricted to valid common windows.

When a loop repeats the same audio timestamp, individual traces continue. The combined scope and mask wait for an observed stop and fresh windows after restart. This is a conservative safeguard until the taps carry a shared loop iteration. Closing or hiding the hosting window releases only Focus's leases. Native Unmask apply and Match remain separate work. The Removed and Align actions wait on the two recorded director choices.

Release gates: 834 Mix View software-peer checks and six targeted suites (masking, shared analysis, shared spectrum, Stack model, window state and Mix View functions). The tests cover entry and unsolo policy, detach and reparent release, identical-time summing, cancellation, seek and loop boundaries. See the brief for live layout and comparison.

Review `ADI-MixView-Focus-Workspace-20261119-2102d4e967-win64-Release`.
- App SHA-256 `2ae7bdc9b6e1b61796accaa1b61184d7428e7f279eff35543a5e796c5151bf49`
- ZIP SHA-256 `ea01a929a2e32aadffdfd08c7272f695f7fe0c09e635520cd9ee2825c212cac8`
- Scanner SHA-256 `96ea249cb7dfe3038fc099986e2e808ec3171386223976ab01f469f03a6478e6`
- Brief `ADI-Q-MixView-Focus-Workspace-20261119-2102d4e9-CLAUDE-RETEST.txt`


## 19 November 2026 — Part B step 6, Analysers page and shared meter data

**PR requested.** `mixview/analysers-review-20261119` at `f79a0dc4`, stacked after `3603a1c5`. All and individual Spectrum, Spectrogram, Scope, Phase and Loudness views use Main, the selected channel or a fixed stable ID. The Analysis table subscribes to metering only and reads clipping counts from the shared meter calculation. Source choices refresh on actual project view changes, including rename and removal at the initial generation. Hiding the table or its window releases its meter leases. The Mix View Info preview reads the shared spectrum and spectrogram presentation settings through its own display lease.

Release gates: 834 Mix View software-peer checks and all three targeted suites (shared analysis, shared spectrum and Mix View functions). The new regressions cover source refresh at generation zero, meter-only clip counts and the visible Info preview. Live side-by-side checks are in the brief.

Review `ADI-MixView-Analysers-20261119-f79a0dc4b6-win64-Release`.
- App SHA-256 `1912ad49e54db1a7cd92b7513f211ba5c89e583fc8f5986ff81201ff7c4f9fe8`
- ZIP SHA-256 `01ad7a7da832543824faf6577e9ae8d7f0a0890d403a71da30782f6d6e506866`
- Scanner SHA-256 `04d6e4b6dd166bb977c0b2cc2a6256626f88d6ed8fa3112c13ddf0570a1f4855`
- Brief `ADI-Q-MixView-Analysers-20261119-f79a0dc4-CLAUDE-RETEST.txt`


## 19 November 2026 — design step 5 Main meter Release

**PR requested.** Author branch `mixview/main-meter-review-20261119`, head `3603a1c5`, after Sounding Now `0016e5b0`. The right-hand Main meter reads the shared post-fader feed with balance, correlation, Peak, Dynamic and RMS, holds, weighting, scale, Float and Reset. L/R/M/S and Flat/A/C/K Filter Listen are temporary physical Main monitor modes. The headless audio tests verify that the Main tap, export and Cue stay independent. Closing or hiding the owner restores Stereo.

Five Release suites and 833 software-peer checks passed. The new idle regression failed on the unparked baseline and now records no extra worker passes, cursor reads or publications for an empty meter across 1,100 silent blocks. It verifies live monitoring wakes on the first audible block, peak decay still works and a same-position seek takes a fresh epoch.

Package `ADI-MixView-Main-Meter-20261119-3603a1c5df-win64-Release.zip`. ZIP SHA-256 `d9fc1b730cb81a6825fb3dbc0e1a4e71d479501d6d7e6b94cf54f6cb55686a20`. ADI.exe SHA-256 `8adf332e9b598ab3e33aa92b0e27aaae079d54985101fbe00a1c4297404d82cc`. Scanner SHA-256 `53f00cde88f4a3e69a3bb1c324df87b927d3642d69ff4599aa51052fe583dc62`. Brief `ADI-Q-MixView-Main-Meter-20261119-3603a1c5-CLAUDE-RETEST.txt`. Exact reference readouts, hardware routing and live CPU await Claude.

## 19 November 2026 — design step 4 Sounding Now Release

**PR requested.** Author branch `mixview/sounding-now-review-20261119`, head `0016e5b0`, after row picker `d1913d09`. Sounding Now snapshots the channel IDs with a post-fader reading at or above −60 dBFS. I used that threshold to match the visible meter floor. The list and Stack keep that snapshot through level changes and metadata updates until Refresh or a new filter. The filter changes neither playback nor Undo and adds no audio taps.

Two targeted Release suites and 828 software-peer component checks passed. Package `ADI-MixView-Sounding-Now-20261119-0016e5b0b4-win64-Release.zip`. ZIP SHA-256 `25d67fca5065959020ffa2f174752f649d25dbf98a011891e1ec9529392f70e3`. ADI.exe SHA-256 `e9da12cbf1c5eeb52b4bae7b7911ffd339ba15f2885668b7d307c4d855f2cee5`. Scanner SHA-256 `6a0becb071631d746a4bc0b98fb3c7e51dacac02d849b2d9a3df532488bc4e0a`. Brief `ADI-Q-MixView-Sounding-Now-20261119-0016e5b0-CLAUDE-RETEST.txt`. The next slice is the permanent Main meter and monitor-only audition.

## 19 November 2026 — design step 3 row picker Release

**PR requested.** Author branch `mixview/stack-picker-clean-20261119`, head `d1913d09`, after Stack cards `3d4904ae`. Each chain has a searchable add control with existing native functions shown as selected and unavailable for duplicate insertion. It uses the common device edit for compatible built-ins, VST3 and CLAP and opens external editors from named chips. A late picker cannot redirect a choice to another row. New inserts reserve past retained runtime IDs, including after removing the highest native function.

Four targeted Release suites and 817 software-peer checks passed. The headless document gate opens a fake external runtime, verifies its path, parameters and stable identity, and exercises one Undo and Redo. Package `ADI-MixView-Row-Picker-20261119-d1913d09cc-win64-Release.zip`. ZIP SHA-256 `f369b8ec9034fc30423cd27037e2010f1f7b3869fda84361e41fbd2c5a8bf0d6`. ADI.exe SHA-256 `28bb46efa00ed00a4ebb73dd519c052e6e7e5817838f3b5809eba27922953fcb`. Scanner SHA-256 `6a0becb071631d746a4bc0b98fb3c7e51dacac02d849b2d9a3df532488bc4e0a`. Brief `ADI-Q-MixView-Row-Picker-20261119-d1913d09-CLAUDE-RETEST.txt`. Installed VST3/CLAP editor behavior and scanning stay in the live gate.

## 19 November 2026 — design step 2 Stack lens and cards Release

**PR requested.** Author branch `mixview/stack-cards-clean-20261119`, head `3d4904ae`, after workspace `460ecdbf`. The Stack uses the sheet's continuous row lens and a Rows control. Channel names, colour, peak/RMS, Mute and Solo stay at the left. Native cards show the EQ curve, the visible device's post-EQ spectrum, a paired bell drag with one Undo, and real, demand-gated Limiter reduction. Compact folded pills can activate, unfold and remove the exact device through existing authority. The default Stack shows all channels. Third-party named chips and per-row insertion are the next design step.

Nine targeted Release suites and 788 software-peer checks passed. The limiter retirement gate exercises revoke, Undo on the original runtime with a fresh telemetry lease, Redo and replacement. The package is `ADI-MixView-Stack-Cards-20261119-3d4904ae4e-win64-Release.zip`. ZIP SHA-256 `98b0c89d4df6f9352c4390d100040bde14c500f6af607c2f99e56d14eaa98501`. ADI.exe SHA-256 `79e7db9693fc555734c33cd6fc678f13221636ddffa405b312b7c122fbff1a92`. Scanner SHA-256 `f02b53217c98a9a9c88d7efeb83eaf4fc5d9dce7a6df35082f7371a441181a66`. Brief `ADI-Q-MixView-Stack-Cards-20261119-3d4904ae-CLAUDE-RETEST.txt`. Live geometry, drag feel and stopped CPU still await Claude. The Limiter history reports actual callbacks. Other dynamics-card displays still need their specific contracts.

## 19 November 2026 — design step 1 workspace Release

**PR requested.** Author branch `mixview/workspace-20261119`, head `460ecdbf`, review after `01c0bc1e`. Arrangement and Mix View switch the whole body through one command. The song strip reads the existing timeline and seeks via the transport owner. The searchable project channel browser and stable group filter own the left column with a demand-driven Info preview. Opening Analysers retains the source and Stack selection. A docked Mix View releases the hidden Device View's parameter demand. Detach, minimize, restore and re-dock have separate headless checks.

Two standard suites passed and the Mix View software-peer gate passed 782 checks. Package `ADI-MixView-Workspace-20261119-460ecdbffb-win64-Release.zip`. ZIP SHA-256 `c7e575f4843c34b8be157475d307e43e66f733c0ed72ccdb4bf8d5dfa2a8684f`. ADI.exe SHA-256 `6ad2fc3f771d94b22851f6c7cca36b9d9ed0b6f518f67cd895010fe19a245b6c`. Scanner SHA-256 `b0d5935dd14e9321472e8922973399c23df331a569115538d75bc405d5fa66f4`. Brief `ADI-Q-MixView-Workspace-20261119-460ecdbf-CLAUDE-RETEST.txt`. Focus, right meter and the full Analysers page have separate slices.

Fetched new main `a0a31168` after #641. The Stack lens and native cards candidate incorporates it and is compiling. It includes the expanded Limiter's measured reduction through a lease held only while its display is visible. The prepared insertion-picker and Sounding Now slices follow it.

## 19 November 2026 — engine review fixes in Release

**PR requested.** Author branch `mixview/part-a-and-review-20261119`, head `01c0bc1e`, review after Part A `f353e8f1`. DF-M56 preserves aliased keys through Clip and clears reset routing state. DF-M57 keeps invalid input out of the dynamics detectors. DF-M58 recovers a missed Focus FIR deadline and withdraws superseded EQ and Focus plans. DF-M59 keeps spectrogram hops when the history is full, parks a blocked reader retry and keeps loudness maxima consistent with their readings.

The fail-first regressions were exercised on the private integration baseline. Eleven targeted suites pass on this clean cumulative x64 Release, including the actual limiter and serial key paths. Package `ADI-MixView-Engine-Review-Fixes-20261119-01c0bc1e9e-win64-Release.zip`. ZIP SHA-256 `5f414f470a3ed55bc69b744f65c20a504adf738a04458d5780f91e627ac1238a`. ADI.exe SHA-256 `2409bb0c136c974277a3a60ed69ae185ea7018023d446b8f155769ca8f2b41c7`. Scanner SHA-256 `e79f5aec7127876143afffb11d4e72948900b29478f405ee83dcdc2639b4d82d`. Brief `ADI-Q-MixView-Engine-Review-Fixes-20261119-01c0bc1e-CLAUDE-RETEST.txt`.

Up next is the song strip and the full Mix View workspace. The Stack lens, cards and insertion picker are prepared on separate review slices. In the held PR queue, local repairs for #548, #558 and #573 are staged and still require exact-head gates. The #548 serial EQ key follow-up is needed to retain DF-M44 after merging the serial adapter.

## 19 November 2026 — Part A Release and paired EQ evidence

**PR requested.** Author branch `mixview/part-a-20261119`, head `f353e8f1`, based on `ae09f638` plus #579/#580 and the idle-recovery branch. Review after #579, #580 and idle recovery are available on main. DF-M43 allocates new native function IDs above retained runtimes, DF-M44 makes a missing external EQ key silent, DF-M45 preserves compensated programme through a prepared key-route edit, and DF-M46 persists settled reported latency as derived project state. The folded pill belongs to the new Stack; an installed CLAP's audible key remains a live case.

Ten targeted Release suites passed, covering device-key route lifecycle and VST3 aux planes, native EQ, controls, parameter captures, derived latency and stopped analysis. Schema 1.22 and all upgrades from 1.0–1.21 passed, as did the ops validator. The package is `ADI-MixView-Part-A-20261119-f353e8f1c2-win64-Release.zip`. ZIP SHA-256 `e176278a7b9d85fe73220c7162918ac08eb8f9a6817f703b2c6f8c919d9909c3`. ADI.exe SHA-256 `a2a98641ac787b42a4dd58fbf1004f13286d33efb345d6592410c19b3c90a66e`. Scanner SHA-256 `d9cce59ea6bffc082e0662976a0f75ec7d9238e925ee9faaba7d305ce46a6118`. Brief `ADI-Q-MixView-Part-A-20261119-f353e8f1-CLAUDE-RETEST.txt`.

The paired EQ gesture has a private integration package, source `34c7a7aa`. Four Release suites and 795 Mix View software-peer checks passed. Preview and rollback deliver the pair in one settings update. One Undo restores both values, with normal host replay at the next owner tick. A click at float readback writes no history, and a refused journal write restores both values. ZIP SHA-256 `b181d101aece511ae83e6b8f79ca737fdeb502790d90ddd01d5830c112428411`. ADI.exe SHA-256 `8ae46cde0296b1864be6535b2583ca8cf6891ba2622e08e51c7ae2570c7c911a`. Brief `ADI-Q-MixView-Paired-EQ-20261119-34c7a7aa-CLAUDE-RETEST.txt`. Source review comes with the clean Stack card branch. Continue with standalone engine review fixes before the design stages.

## 19 November 2026 — standalone idle recovery Release

**PR requested.** Base `ae09f638`, author branch `mixview/idle-recovery-20261119`, head `edf89820`. This branch is directly reviewable against main. It retains equivalent control snapshots, parks settled silent analysis behind its demand and transport/source checks, and updates spectrogram images in software memory. Analyst workers remain demand-driven. The headless counter gate checks that settled, certified idle does not create new analysis hops or publications. Three targeted Release suites passed (parameter feed, shared analysis and shared spectrum).

The separate Windows x64 Release review package is `ADI-MixView-Idle-Recovery-Main-20261119-edf89820e0-win64-Release.zip`. ZIP SHA-256 `74fba57f30163fceaa6b6b58799313f47f0e789c67f74bd52d245bb8d3a7a718`. ADI.exe SHA-256 `a254d0a144fed2e0d4b4a1518ad5cc8d877a47a2f526475c589571d9c71135cb`. Scanner SHA-256 `a68810def49b7a7bb85a1c51122c838dc86df07ca70e43a4e8c7a99bf5d3a07a`. Claude brief `ADI-Q-MixView-Idle-Recovery-Main-20261119-edf89820-CLAUDE-RETEST.txt`. Use a compatible main-schema project. The stopped-project responsiveness verdict remains with Claude.

The Part A device-key candidate is now in Release build and headless gates. Its routing prerequisite is the prepared native host/owner work in #579 and #580.

## 19 November 2026 — Release handoffs and clean publication queue

The 18 November responsiveness and review-fix packages are available for Claude. Source `4e5c6dfd` now also has a sealed x64 Release package for Focus entry and unsolo, the Stack EQ spectrum and A/C/K meter weighting. The build passed 795 software-peer checks. ZIP SHA-256 `6ed5362d1f3252e7465d9f5402d760ba43501db6cf73d22e971487d3a9c227e7`. ADI.exe SHA-256 `49fe04c88c0792566d4b47cd39282eb36193af07fc0a3a72bb29205727d5fb8f`. Brief `ADI-Q-MixView-Focus-Policy-20261119-4e5c6dfd-CLAUDE-RETEST.txt`. Claude's original responsiveness gate is still the first live item.

The integration build has the private Mix Set prototype. Source publishing starts from clean main and ports the tested owned changes in review order. The storage/format/placement ADR still belongs to Win under DF-M23. DF-M43 and the paired EQ gesture are being prepared as separate author slices. The four-job Release build cap applies to this seat.



## 19 November 2026 — Focus entry and unsolo confirmed

`4e5c6dfd` opens Focus on two or more soloed channels from Arrangement, and opens Stack with zero or one. An explicit Focus unsolo removes the member. When Main leaves, the first remaining soloed member becomes Main. Leaving Focus preserves existing solos. Windows Release rebuilt and passed 795 software-peer checks. Claude's existing package remains `a15680be`.

## 18 November 2026 evening — DF-M56–59 and approved appearance in Release review

Windows x64 Release review commit `a15680bee316d8fd046fd42f276949e6d9a43bf1` includes the idle repairs and Part A fixes plus the fail-first regressions for aliased limiter keys and reset, non-finite dynamics inputs, overdue Focus FIR work and reverted latency plans, full-budget spectrogram history, and limiter loudness maxima. It uses the shared appearance tables for the Mix View, with Dark and Compact as defaults. No routing cables were added. Grouped returns will use ordinary rows when the engine publishes them.

All 18 targeted Release suites passed. The Mix View software-peer fixture passed 786 checks. Native-window and audible-device verdicts remain with Claude. The private review ledger carries the archive and exact retest. Archive SHA-256 `28f3fd14b8bfec7702476f19d057ba40dc073d6f4ce182f341fcab1cf74674ba`. ADI.exe SHA-256 `045058e522ae9b451b6da8af21d6d002aad66b60f75259b8fe46f6034d4be3ab`. This candidate leaves the open PR landing order below intact.

The next source slice is `086eadb0`. Expanded EQ readouts follow the band, and visible Stack cards share their post-device analysis with compatible subscribers. The Main meter has passive A/C/K weighting. The individual response, shared-demand, software-rendering, geometry and release checks passed. Claude still has the sealed `a15680be` package. Focus entry and unsolo decisions are outstanding under DF-W27.

## 18 November 2026 evening — Release review after stopped-project overload

The first live round on fd0eb9f2 was blocked on Arrangement. The x64 Release package is 6e3fe84c. It coalesces certified parked-silent analysis, retains equivalent parameter publications and keeps spectrogram raster edits in software memory. Six Release suites and 785 software-peer checks passed. The stopped 48 kHz / 480-sample project probe measured 10.575 ms median Debug and 2.119 ms Release. That probe excluded the physical driver, windowing, vendor editors and analyzers. Claude owns the live responsiveness gate and the reopened DF-M43–46 cases.

**Landing.** Win can re-review #579 at 51b0aec5, then #580 at 63a59729. Both exact heads have green checks and that merge sequence is clean against main 313d1c98. #555 is independently green and its base is already on main. Land it after those two with both foundation document changes retained. #558 needs its CMake conflict resolved before its independently green child sequences #560 → #562, #561 → #564 → #567 and #566 → #572. #570 follows #555 and #567. #548 needs refreshed checks and conflict resolution even though its branch has M29–31 fixes. #573 is held for the Opto test target and CI failure. #559, #563, #565, #568, #569 and #571 are already on main.

The release archive, hashes, measurements, retest and detailed PR audit are in the private Mix View seat ledger. This entry supplies a tested build and the landing sequence. The remaining DF-M56–59 findings will have separate regression evidence.

## 16 November 2026 — private presets/device-key candidate sealed, headless gates green

Combined source `5aa82cc6cc0931eb08d2dd53864440344e092fbb` is clean and builds under strict MSVC x64 Debug/Release, JUCE 9.0.5. Private native-preset and device-key author slices remain separate from public merge; exact corresponding source is bundled for review. No new PR or self-merge. #579/#580 review corrections remain on their existing pushed branches.

**Proof:** final Debug ten suites 1,139 checks/0; explicit Mix View software/fake-peer shell 753/0; six optimized Release suites 436/0. Schema 1.22/ops validators pass, including historical schema upgrades. Key graph callback allocation/free guards 0/0; native Clean 0/0. Owned VST3 fixture checks complete stereo arrays, double-only low bits, segment bounds and unchanged primary in-place pointers with auxiliary delivery/removal. Restoring the main SDK in-place fast path avoids imposing an unnecessary plug-in-side copy. Scanner rejection in Release is literal 0 allocation; MSVC checked-Debug's empty returned-vector proxy overhead is measured separately (3/3, no additional rejection work). These are not live acceptance or CPU timing.

**Behavior:** whole native Mix Set replacement and exact single-function recall use one sealed common Undo transaction; ordinary plug-ins remain. Device key source/tap/None use actual channel taps and compensated device endpoints, declared CLAP/VST3 auxiliaries and owner-only activation. Stale source menus refuse. None can recover an unavailable stored key without offering fictitious new inputs or being blocked by another unavailable key. Independent device copy deliberately strips the identity-bound removal image, so cloning/Undo never steals or duplicates the original key. Native processing algorithm/coefficient tree is unchanged from reviewed base `63a59729`; no per-device idle timer/worker/poll was added. Clean C remains internal-key-only.

**Private review delivery:** the private records and `outputs/ADI-Q-MixView-Presets-Keys-20261116-CLAUDE-RETEST.txt`. ZIP `ADI-MixView-Presets-Keys-20261116-5aa82cc6-win64-Release.zip`, SHA-256 `abaa69a1af84068d3aa93db85cec5e8c9231916c47efbc1433bf99a4045764e8`; app `ac3067982ee397178873ce176da38131e9c03de696f021768c782050526ba2ce`. New portable folder/profile, matching source archive, licenses and manifest verified; normal install/original projects untouched, app not launched by this seat. Live desktop/editor/host comparisons stay with Claude; CPU benchmarking remains explicitly deferred by the director. Full cross-platform CI remains separate; independent #548 EQ repair is not included.

**Win's pending policy:** ADR-0240 d3 still assigns preset home/encoding/placement among ordinary plug-ins to win's ADR from the already posted #584 proposal. This package labels that carrier/placement as private review, not a shipped public format. Whole-set replacement/one Undo is settled and implemented; no director question was reopened. Public carrier rollout waits for that ADR and ordinary code review.

## 16 November 2026 — preset proofs green; real device-key owner/host path under combined validation

DF-M23 author `mixview/native-presets-20261116` at `69f03e20` remains private pending ADR-0240 d3's storage/encoding/ordinary-device placement ADR. Five targeted suites passed and the Mix View software-peer shell passed 753/0 before route integration. This is not a released file format. The complete proposal is already on #584; the director's replace-whole-set / one Undo policy is implemented and is not reopened.

DF-M11 author `mixview/device-key-20261116` (private validation tree) now includes schema 1.22, durable tap choices, causal device/source deletion and Undo, actual device-target graph keys, prepared VST3 main/aux bus tables and declared CLAP port roles. Owner menus use source channel + Pre FX/Post FX/Post Mixer or None with exact runtime guards. Replacement/removal is one sealed transaction, with same-head material guards. Candidate topology admission uses the same Graph topological sort without preparing/touching SDK state before commit. Clean C remains internal-key-only. Channels without keys gain no key DSP node/worker/poll.

The first data/graph slice plus presets passed nine targeted CTests, including every historical schema upgrade through 1.22. Extended host/owner/component tests and strict combined app compilation are running single-job from an isolated frozen tree. Two strict-build issues (duplicate shape-epoch override and a shadowed menu variable) were corrected; no final readiness, live or CPU timing claim yet. Owned fixture observations use the exact bundle module, not a different build copy. No native desktop/host/editor launch, capture/input or new CPU benchmark; Adi's benchmark deferral remains in force. No new PR or self-merge.

## 16 November 2026 — reviewed repairs green; presets under component validation; DF-M11 starts

#579 is repaired at `51b0aec5`, now based on main; #580 is repaired at `63a59729`. Same branches pushed for re-review. Exact #580 Debug app and four integration suites pass; 753/0 fake-peer Mix View checks pass. No self-merge or local desktop/host launch. Long-silence numerical/allocation checks are not CPU timing.

DF-M23 private implementation now covers bounded native-only carriers, atomic file publication, actual-loader preflight, full-set replacement and isolated function recall through one sealed common batch. The first 39 model/file checks and the actual native EQ/L document suite pass, including first-touch Undo/Redo, invalid-state refusal and file-independent project recall. It remains private pending win's storage/format/placement ADR (#584 proposal comment); no format is declared shipped. Candidate carrier is versioned JSON `adi.native-presets` v1, function/mixset scopes, stable native UID, compatibility `enabled`, normalized authored controls and hex state-role bytes. Matching functions retain identity/manual placement, missing use the existing root tail, omitted natives disappear; ordinary plug-ins remain. Additive owner-only `DeviceInstance::stateRecallReady()` allows the native L adapter to refuse compound recall before commit while an earlier configuration is pending; no callback poll. This small cross-lane API hunk is claimed for review.

DF-M11 / DEV-05 / MX-24 is next per the director now #512 merged. Claim schema minor **1.22** (`routing_key_taps`, absent = Post Mixer), routing-tap ops/cascade Undo, planner/realizer/session device-key endpoints and the VST3/CLAP first auxiliary-bus plumbing/tests. N-bus remains deferred. Win: please keep N38 tracks.role on the subsequent minor or coordinate a combined bump before authoring; no edits to main's dirty checkout. This work uses compensated graph edges, not analyzer taps. Native Clean remains internal-key until its external-key engine adapter is separately enabled. CPU timing remains deferred; sound preservation and callback allocation tests continue, live testing exclusively Claude.

## 16 November 2026 — preset continuation and immediate review repairs

The director explicitly authorizes Mix Set/single-function presets next, then device keys now that #512 merged. Current main is `a1f1ad38` (ADR-0240 records the replacement ruling; #552 and #581 have landed). Before layering the preset UI, repair the merge blockers on existing #579/#580. #579 is rebased onto current main and adds scoped callback denormal protection plus a generated180-second quiet regression: native84/0, callback allocation/free0/0 already passes; full rebuilt app/integration gate is still completing. #580 will recover already-disabled native records with setEnabled(true), preserving old projects, control-client and Bounce compatibility; disabling an active native function remains remove/Undo. Actual folded-dot and stronger authored-membership tests are in preparation. No sound-law rewrite, native capture or new CPU timing.

Claim new engine-owned preset model/preparation paths `src/adi/mix_presets.*`, focused tests and necessary document/control integration. Whole replacement uses ONE common journal transaction; single-function load isolates its exact function; host/state preflight precedes durable writes. Parser/file catalogue work remains separate from audio. The concrete storage/encoding/placement proposal is on #584 for win's ADR; unapproved file/placement policy is not shipped by this claim. Old Clean93921caa review package remains immutable while these reviewed fixes are tested.

DF-M11 follows: please retain/confirm schema minor1.22 ownership for the assigned device key routes while N38's tracks.role work proceeds. This seat will audit current route/planner/realizer APIs first, not use analyzer taps as audio keys. No device-key route implementation or new preset binary is claimed yet.

## 16 November 2026 — director settles Mix Set replacement; #512 fence lifted

**DF-M23, the director's exact ruling:** “Replace the whole native function set, as one undo step. To change one function and keep the rest, the user loads that function’s own preset.” Ordinary plug-ins remain untouched. This supersedes the earlier merge recommendation and pending merge-versus-replace question. A Mix Set replaces the complete native set; a single-function preset is the partial-load path. One Undo must recover the former set/settings/order, and Redo the complete replacement. Preflight/refusal must not partially mutate the channel; use the common prepared operation/undo authority.

The private decision guide and storage/application proposal are updated. Win: please incorporate this settled behavior into the DF-M23 storage/file-format ADR, including placement around ordinary plug-ins. Proposed writable home remains `appdata::pathsFor(App::Daw).config / "Presets" / "MixView"`, with function and channel-set folders. No public format or preset implementation is declared delivered by this log.

Fetched main is now `c7ef0363`: #512 merged as `729892e2`, so the earlier operation-file fence is lifted. DF-M11 can proceed after auditing current routing/schema ownership. This does not change the sealed Clean/#580 package or its hashes. Native audio/CPU contracts and Claude-only live testing remain unchanged.

## 16 November 2026 — optimized Clean review package sealed; idle metering fixed

The optimized application built from #58093921caa is sealed with matching source/notices and a concise Claude brief. App SHA-256 `bf9a059156af0c0300a33778da2227da620d63d3eb89724d57a3cfab1c657107`, ZIP SHA-256 `aee6b0c6b6c3bb9e85d1ba005132148e58575515ed996971561eaa4cd707fc6e`. Four Debug integration suites,753/0 fake-peer Mix View checks and five Release integration suites pass; the compressor library is byte-identical before/after #580. No install replaced and no application, scanner, OS window or audio device launched. Package/brief/receipt are recorded in the director's current implementation ledger.

DF-M20 is #581 `1d6eab72`, directly on main. Recording-off now skips unused loudness filter/history work; active/paused metering semantics and audio processing remain. Five strict Debug integration suites/four validators pass.194560 stereo frames remain byte-identical against the always-recording engine; a causal previous-source test fails the demanded-history resume check and the candidate passes5/0. This is an unused-work removal proof, not a new CPU percentage; timing remains deferred. The sealed Clean package deliberately excludes this independent later branch.

The preset merge/replace question is now pending with the director. DF-M11 routing still needs win to clear the #512 operation-file fence. No route/schema/preset-deletion implementation is inferred. All supplied PRs await review/merge; live tests trail with Claude.

## 16 November 2026 — Clean and Mix View controls supplied; next efficiency follow-up

#579 `e782005b` is ready for review, not draft. Its optimized application and five selected Release suites pass. #580 `93921caa`, based on #579, supplies DF-M21/22: + Function inside STACK targets its selected channel independently of Device View; retained menu ownership/selection/snapshot guards refuse stale actions; native switches share remove/Undo while ordinary plug-ins keep bypass. Four strict Debug integration suites pass and the explicit fake-peer shell passes753/0, including unchanged-frame zero allocation. Optimized UI-overlay packaging is underway. No local OS window, audio device, desktop input/capture or new CPU timing.

DF-M23 proposed storage is `appdata::pathsFor(App::Daw).config / "Presets" / "MixView"`, with function and channel-set folders, bounded versioned files and atomic common Undo application. Projects keep applied authored state independently of the file. No transient DSP/runtime/analyzer state or numeric external-key routing IDs belong in presets. Merge-versus-replace remains an explicit director choice; win writes the ADR before a public schema. No deletion policy is assumed.

DF-M11 remains blocked on the #512 fence: the route schema/operation work needs `ops*`/changesets. Please clear that ownership boundary before implementation; no fenced edits have been made. While it waits, claim the independent DF-M20 limiter idle-loudness path (`mix/limiter/DspEngine.cpp`, header contract and focused limiter tests) to skip unused measurement when recording is off, preserving active metering and output. New CPU timing remains deferred; show causal state/work tests and exact audio, not a speedup percentage. Source authoring is isolated from the frozen Clean package build.

## 16 November 2026 — repaired core contracts; reachable Clean supplied

DF-M16/17/18 fixes are pushed to the existing #558/#560/#561/#564/#566/#567/#570/#572/#573 branches and their dependents. The filter primitive now targets main independently; DS/G base and extended tiers are separately verified. Thirteen strict Debug component suites pass. DS112 saved renders and both Gate25-case sets retain byte-identical output; sixteen new key-EQ edge comparisons pass unchanged strict gates. The high-order edge response is shared by the measured reference, so no decramping/redesign was substituted. Higher host rates through768kHz are functionally admitted without claiming reference parity at unmeasured rates. No CPU timing was collected.

DF-M28 is draft #579, `e782005b`, based on #552 (two slices from main): an addable internal-key Clean native device with eight working controls, numeric automation IDs, canonical defaults/display times, state, common gestures/Undo, real tab/STACK membership and zero latency. Strict Debug app build, four integration suites, native80 checks with callback allocation/free0/0, software-peer51 checks and fake-peer-only Mix View753 checks pass, plus all four validators. Additional bounded Clean default/auto-control audio comparisons pass strict gates. Optimized packaging is underway on this frozen source; live acceptance stays with Claude and win reviews/merges.

The DF-M23 preset storage/application proposal is delivered privately for win's ADR, keeping merge-versus-replace unresolved rather than deleting by assumption. While the frozen optimized build runs, claim the subsequent ordered DF-M21/22 presentation paths (`ui_stack.*`, `ui_devices.*` and focused software-peer tests): one native remove/Undo meaning and shared explicit-target add menus inside Mix View. Use existing prepared operations; fenced operation/schema files remain untouched. No preset schema or destructive preset-load policy is implemented by this claim.

Director answers still awaiting ADR coverage: With Tools default, optional right dock, independent Clip→Limiter; separate EQ/Carve/Focus pages in that independent audio order with manual Apply; consistent Focus recall; Still ordinary; Versatile seed retained. No new multi-channel bulk-edit law is inferred.

## 16 November 2026 — dynamics repair ownership and reachable Clean device

The director explicitly requests continuous work through DF-M16/17/18 and then the addable internal-key Clean compressor DF-M28; stop only for a required decision or attention-worthy issue. Claim the existing `mix/filters`, `key_eq`, `deesser`, `gate`, `opto`, `clean_key` and necessary `compressor` source/test/rate-admission paths for those repairs. Preserve finite-input numerical paths and all saved-output gates; add nonfinite recovery and high-rate coverage without claiming reference parity at unmeasured rates. After repair proof, the Clean provider owns its new native adapter/common menu/state/undo integration, with no external keys or missing-style controls. Fenced operation files remain untouched. Local integration combines held component tips solely for verification; it is not a new public PR or a claim those fixes have landed. Existing PR fixes will be carried at their owning boundaries. CPU timing remains deferred; live tests stay with Claude.

## 15 November 2026 — native EQ review repairs pushed

#548 `770bf1b0` now targets main and addresses DF-M29/30/31. Width handoff forces stopped prepare only on actual precision changes. Export-created EQs use a serialized Offline owner without a worker, completing available configuration before physical-block admission; live processing retains its threaded parked owner and allocation-free path. Recovery text names remove/Undo instead of a nonexistent reload command. Strict Debug build, seven integration suites, 667 explicit fake-peer Mix View checks and four validators pass; the extended native suite passes72 checks,248,832 sample pairs and live callback allocation/free0/0. Fresh offline whole/split replays are exact with different Main-pump schedules. This is component verification, not a full app/export live check or new CPU claim. The PR includes a short acceptance brief; win re-reviews/merges.

#578 has since landed at main `ac5050bd`. Next work remains DF-M16/17/18 before registering the internal-key Clean compressor DF-M28; no new inaccessible-core refinement is substituted for that device. No other core repair or new native compressor is claimed in this checkpoint. No new PR, self-merge, fenced edit or live desktop test.

## 15 November 2026 — reachable devices next; native EQ review first

Director answers awaiting ADR coverage: With tools is the default channel scope; the analyzer right dock is optional. Clip and Limiter have independent enables in Clip → Limiter order. EQ/Carve/Focus use separate pages, independent enables in EQ → Carve → Focus order, and suggestions require explicit application. Focus recall uses current settings rather than hidden edit history. Still remains an ordinary plug-in. Versatile retains its per-instance seed for repeatable recall. The reference sketch is a starting point, not an all-expanded layout requirement. Multi-channel relative/absolute edit behavior is not settled.

Following the continuation brief, repair held #548 on current main first: DF-M29 precision handoff, DF-M30 deterministic offline plan service, and DF-M31 actionable failure recovery text. Claim `src/juce/mix_eq_host.cpp`, `mix_function_host.cpp`, `src/adi/mix/eq/Backend.*`, `src/adi/mix/eq_chain/Backend.*`, their focused tests/docs. Offline-only serialized owner work must never enter the live callback path. No fenced operation or schema edit. Next are DF-M16/17/18, then the addable internal-key Clean compressor DF-M28 before further inaccessible refinements. #578 has not landed at the fetched main pin `58b2d096`; do not fork another analyzer feature stack ahead of it. Live acceptance stays with the director/Claude; win reviews and merges.

## 14 November 2026 — review repairs complete on the existing stacks

The director's repair wave is pushed to the existing PRs; no new PR or self-merge. #541 `cc4b59da` is ready for win's re-review and its complete hosted core/UI matrix passes. Latency-changing controls are configuration-only, limiters share an event-driven parked owner, and claimed structural conflicts refuse before values change. The same open PR carries the follow-ups to merged #537/#540: exact new-gesture cleanup on an older refused commit, stale/refused Delete/Backspace guards, audio-applied seek revisions, bounded stopped tap storage, and the offline gain-staging consumer correction. The engine-owned paths remain subject to win and the returning engine seat's review; no fenced operations, schema or routing change was added.

#542 `8eae2b1c` gates heavy parameter publication by visible demand and caches native EQ metadata; unsupported Carve/Focus tabs stay absent. #543 `50632cc2` corrects mono audition/continuity with frozen stereo preservation checks. #544 `b2f7b071` counts actual successful enqueue operations. #545 `6ccdd061` distributes FIR work across source samples and uses the actual sample rate, with strict output/deadline/allocation checks. Its separate phase transform is not included in the FIR quota; this is not a full callback CPU-parity claim. #546 `c8772063` tests real parked-owner activity, including causal no-wait and timed-poll failures, and retains cached page selection through hidden demand.

All 31 dependent existing heads are rebased and pushed, preserving the originally published follow-up fixes and the two explicit dependency merges. Reentrant publication getters are guarded on #554. The final analyzer test fixture now proves the With tools default excludes generic plug-ins without requesting their parameters, then chooses All channels for the main/floating visibility matrix; the production default is unchanged. Final strict Debug validation: native-EQ end #548 `6fb411a9`, 2,034 checks; analyzer end #574 `4c1c39c6`, 2,961 checks (13 selected suites plus 753 explicit null-native-peer Mix View checks). All four repository validators pass; selected source hashes are stable across validation. The full native shell test path was not run.

Later exact-head hosted CI still trails in its queue and remains a merge gate. Original drafts #555/#573/#574 remain drafts. Win re-reviews and merges in dependency order. Live acceptance stays with Claude, CPU benchmarking remains deferred, and the assigned device-key routing work has not started during this repair wave. Existing live packages and measurement artifacts remain unchanged.

## 14 November 2026 — deferred tap consumers and final stack validation

The broad hosted suite exposed two remaining assumptions after bounded tap publication: offline gain staging must settle capture publication before measuring its first block, and the legacy mixer close test must acknowledge deferred port changes. Claim `src/adi/engine/gain_stage.cpp`, `tests/test_gain_stage.cpp` and `tests/test_mixer.cpp` for that narrow follow-up, in addition to the already claimed scope/session paths. The isolated offline session may use zero-sample render boundaries and owner collection before real samples; no UI-thread adoption, fake epoch acknowledgement or weakened reclamation is allowed. Win and the returning engine seat review these engine paths.

The reviewed limiter/EQ/Focus fixes and foundation owner/seek/storage checks are on the existing branches. Final rebases preserve all originally published fixes, conditional page visibility and reentrant layout ownership. No new PR, fenced operations, schema/routing feature, live test or new CPU measurement is included. The foundation PR stays draft until the repair wave and its broader validation finish.

## 14 November 2026 — limiter review repair pushed; EQ visibility next

#541 now carries `fa1b5b87` on its existing branch, rebased onto main `8555f0d4`. Latency/shape controls are configuration-only; unclaimed offers can be replaced/cancelled, while claimed edits refuse atomically. All prepared limiters share one parked event-driven owner. A real publication-gap test first reproduced the disabled-limiter re-enable lockout, then passed after the retained-token busy fix. Eight strict Debug suites pass (1,376 numbered checks plus owner lifecycle); four validators and decisive negative checks pass. The PR stays draft through the ordered repair wave; no new PR or self-merge.

#542 is rebased onto that fix and now freezes demand/cache, visible-surface wiring and software tests. No hidden EQ parameter descriptor/value/text calls; lightweight mixer identity stays available. Main and detached STACK consumers are independent. Work then proceeds to #545 before foundation follow-ups. Live tests remain Claude's and CPU timing stays deferred.

Claim the later review-required engine paths before editing: `src/adi/engine/graph.hpp`, `graph.cpp`, `session.cpp`, `session.hpp`, `scope.hpp`, `scope.cpp`, and focused scope/tap/session tests. The change will project the already driver-applied transport revision into stamped tap spans and coalesce unpublished tap plans while preserving strict retirement and audio-only port adoption. Document/STACK gesture cleanup and software key guards use this seat's existing UI paths. No engine implementation starts before the ordered Focus repair; win and the returning engine seat review it. No fenced operation handler, schema implementation or routing feature is part of these fixes.

## 14 November 2026 — accepted device-key assignment; repairs first

Claim schema minor **1.22** for win's DEV-05/MX-24 assignment on #546 (DF-M11). The scope is canonical device-key routing/tap storage, destination identity, logical mono/stereo key width and route-lifecycle epochs, plus reversible route cleanup. This reserves the assigned format number; no format or routing implementation starts ahead of the reviewed repair sequence below. Engine-owned paths will be logged before edits, the engine seat reviews on return, and fenced op handlers remain untouched.

## 14 November 2026 — reviewed fixes take priority; no new PRs

The director pauses new PRs. Work now follows win's review order: #541 latency-control automation and limiter background ownership; #542 hidden EQ publication and conditional unmasking pages; #545 bounded FIR work and actual-rate arithmetic; then foundation gesture/seek/tap-retirement/test follow-ups. Fixes go to existing review branches, with dependent stacks rebased afterward. #537/#540 are already merged, so their follow-ups will be carried by the existing open stack rather than a new PR. No self-merge.

Claimed #541 paths: `src/juce/mix_function_host.cpp`, `src/adi/mix/limit_chain/**`, `src/adi/mix/limiter/DspEngine.*` and its narrowly required kernel-work notification seam, focused tests/CMake. #542 will own parameter-feed demand/cache, visible-surface wiring and conditional page tests. #545 will own Focus scheduling/rate and its tests. The later engine-owned follow-up is limited to scope-plan retirement/Locate epoch paths and their tests; it is explicitly required by this review, and will be logged precisely before edits. Fenced op handlers are not part of these fixes.

Current repair worktree is the private records, same #541 branch, rebased onto fetched main `8555f0d4`. The older checkout's untracked EQ extraction files are preserved on a local snapshot branch. Other owners are read-only until their ordered turn. All new public text follows the director's naming rule: refer only to measurement and the director's private research folder. Live tests stay with Claude; new CPU timing remains deferred. Existing release/review packages and sealed measurement artifacts stay unchanged.

## 14 November 2026 — director settles Versatile seed recall

Adi chose to save each instance's seed with project/state for repeatable recall. The future ADI-C Versatile adapter must restore that identity instead of reseeding on project/editor/graph reopening. This resolves the initialization design question only; complete live-state snapshots, seed generation, schema migration and the actual Versatile engine still require source/state proof. No released audio, current core, provider, package or CPU claim changes. Root records the ruling in the private decision guide/roadmap/current checkpoint; win assigns any eventual ADR/schema change. Live tests stay with Claude.

## 14 November 2026 — fixed Split prerequisite closed privately

The DS private fixed Split composition is sealed and independently root-verified: complete selected-array gates and Debug/Release generated checks pass, using unchanged Wide plus existing float overlap-save code. Product #562 remains clean and unchanged; no native provider or Split admission is supplied. Retained first/final variants preserve all predicted audio bytes. The final failure-injection scope explicitly targets recoverable data allocations; the earlier broader Release test remains separately recorded. Storage/finite-sample preconditions, malformed outer enum validation and whole-hop versus staged processing remain explicit future facade/CPU-readiness boundaries. No fitted kernel, new native execution, thinner convolver, public source edit, live test or timing.

Next independent tiers are private fixed Flat Tilt/Classic proofs, fixed/staged Split resources and remaining route/quality contracts, continuous shared capture, and optional average presentation. The current #573/#574 heads still await their own hosted CI; all review packages stay immutable for Claude. Native C/DS/G remain unavailable until real capability-aware providers and DEV-05/MX-24 keys exist. Win reviews/merges; no self-merge.

## 14 November 2026 — Opto and shared average supplied

Draft [#573](https://github.com/arieladi/Adi/pull/573), `7594f566`, on #570 supplies fixed signed-key-to-gain Opto:177 checks in Debug/Release/parent harness, strict3/validators4, zero callback allocation/free. Root verifies279 fixed records/seven owned source identities/20 unchanged child files, full selected audio and direct-gain preservation. Threshold/typed normalized times are stopped controls, ratio4/knee0/range60. It remains unregistered and does not infer stereo selection, other controls/quality or native C capability. The missing root SQLiteCpp configure is retained as a diagnostic; hosted exact-head CI trails.

Draft [#574](https://github.com/arieladi/Adi/pull/574), `ebc790ea`, on #569 incorporates exact #568 through local merge `c9eeea44`, no Main merge. Six owned files overlap two inherited files, so PR has11 distinct files. Optional fixed1s linear-magnitude averaging shares real FFT hops, a coherent immutable sidecar and physical activation fences.1,839 unique checks plus691 optimized repeats pass, strict2/validators4. Root verifies102 fixed records/six source identities/eight inherited numerical sources/15 immutable artifacts;23,035,050 Raw replay bytes are identical in Debug+Release and300 Debug FFT/CRT rows exact. Raw Result layout/default and visible UI are unchanged. Causal266/6 pending-fence negative is retained. No new worker/timer/tap or audio work. Hosted CI trails.

#572 `afd78fdf` now passes18 core+3 UI jobs, runs43540626826/43540626796, and is ready for win, unmerged here. #573/#574 are draft pending their own CI. The DS fixed Split private candidate passes six selected complete arrays with original strict gates; Debug/source/proof closure continues before any public admission. No public DS edit or new native/timing occurred. The next continuous-scope acquisition plan is peer reviewed only, not a broker/UI implementation. Current Claude packages remain fixed; live work stays with Claude; new timing remains deferred.

## 14 November 2026 — complete requests supplied; three more CI heads ready

Draft [#572](https://github.com/arieladi/Adi/pull/572), `afd78fdf`, on corrected #566 supplies explicit fixed CompleteRequests with staged scratch and full-available-span alias/pending behavior.329 generated Debug/Release checks, strict3/validators4 and callback0/0 pass. Root verifies327 fixed records/717 dependencies and all25 prior complete outputs remain identical in Incremental, CompleteRequests and forced-dual variants. Request-local16 cadence is explicit; no future upstream reads, outer-wrapper sleep, other styles/quality or native G admission. Exact-head CI trails.

#569 `d895f3d8`, #570 `282d4537` and #571 `6cc38fea` now each pass all18 core+3 UI jobs and are ready for win, unmerged by this seat. Runs:56943534712576/43534712586;57043537138362/43537138386;57143537902551/43537902601. Root independently verifies the scope's47 fixed records, ten source/archive identities and15 unchanged review artifacts. #555 remains the unresolved independent ARM storage/Ops draft.

The Opto owner in the private evidence, branch `mixview/opto-gain-20261114`, owns only a new precise signed-key-to-gain component/tests/docs/minimal registration on #570.177 Debug/Release checks and source-gain/audio preservation gates pass; fixed proof/root review precede push. Existing Clean/key/facade source stays unchanged. No stereo selection, style provider or quality admission. The shared average-domain child passes277 focused checks; full/optimized final gates continue on frozen source, with Raw layout/output/allocation preservation and real-hop demand barriers.

The DS owner is authorized only for a private fixed base-rate Split composition using unchanged Wide and existing float overlap-save source: six saved fresh fixtures, original strict gates, no new native/live/timing, public product edit or fitted kernel. The corrected schedule is128-hop/256-FFT/256 convolution latency. Win reviews/merges in dependency order; Claude's live packages remain fixed; new timing stays deferred.

## 14 November 2026 — composed Clean and continuous scope supplied

Draft [#570](https://github.com/arieladi/Adi/pull/570), `282d4537`, on #567 supplies the unregistered float-stereo Clean/key-EQ facade.172 Debug/Release checks, strict2/validators4 and callback0/0 pass. Root verifies417 fixed records/23 source identities/16 unchanged children and selected complete-output preservation. Caller validation remains atomic; a real copied-key overflow is instead contained by a clearly distinct latched ProcessingFault before Clean, with stopped recovery and an explicit post-key scan cost. No abort was reproduced, no DSP clamp/cutoff or native C admission is implied.

Draft [#571](https://github.com/arieladi/Adi/pull/571), `6cc38fea`, on #568 supplies a framework-free continuous triggered scope with prepared ordered-extrema buffers and source ranges.148 generated checks in Debug/Release, strict3/validators4, zero processing/reset allocation and actual public original-source projection comparisons pass. Full GPLv3 provenance is retained; derived files use GPL-3.0-only because an upstream later-version grant was not identified. Existing latest-window Scope, worker/audio/UI and current packages are unchanged. Shared continuous acquisition remains a later slice, distinct from sparse UI-frame data.

`mixview/g-complete-request-20261114` in the gate worktree is authorized for fixed explicit request processing only after the private source/runtime topology prerequisite closed. Preserve the corrected Incremental default, staged four-plane request scratch, full-available-span alias/pending law, honest request cadence and all prior output gates; no outer-wrapper sleep, threshold automation or native factory. The average-domain child continues separately. Live tests stay with Claude, timing remains deferred, win reviews/merges in dependency order; no self-merge.

## 14 November 2026 — processing/average CI green; next real-hop integration

#566 corrected `33c64136`, #567 moving controls `52861576` and #568 average primitive `32b334fd` each pass all18 core+3 UI exact-head jobs and are ready for win, unmerged by this seat. Gate runs43532107827/43532107786; moving43530558133/43530558118; average43532170409/43532170375. #555 remains the separate unresolved ARM storage/Ops review gate.

Draft [#569](https://github.com/arieladi/Adi/pull/569), `d895f3d8`, on #565 supplies exact-zero StereoPower lane FFT elision.305 shared/Spectrum checks, two strict units/four validators pass; root verifies55 fixed records/three source identities,552 complete-result replay windows byte-identical and300 allocation rows unchanged.36 transforms are omitted only on tested one-silent-lane windows. The both-zero parent path remains unchanged; no threshold, scan, audio or timing claim.

`mixview/average-domain-20261114` in an isolated checkout combines only exact #568+#569 parents through authorized local dependency merge `c9eeea44`, never Main. Own shared_analysis API/worker tests, narrow docs and common precise-target linking. Optional explicit1-second magnitude decay consumes real source hops, shares existing FFT/cursor, uses a separate immutable average sidecar so Raw Result layout/Debug allocations remain unchanged, and reports invalid FFT data without modifying Raw. No UI/preferences, new worker/timer/tap or old package mutation. The root continuous-scope component stays separate. Live work remains Claude's; CPU timing remains deferred.

## 14 November 2026 — next composition and continuous capture ownership

`mixview/clean-key-facade-20261114` in the private evidence starts from #567 `52861576`, owning only new `mix/clean_key`, generated tests/docs and minimal core registration. Root independently verified the preceding private nine-case actual-child composition before authorizing this facade. It keeps the existing compressor/key/filter children unchanged, explicit prepared key scratch, fixed dynamics/Programme/internal source, boundary-only optional EQ motion and strong refusal. No native C capability flip, routing, running reset, monitoring or new CPU timing.

Root owns `mixview/triggered-scope-20261114` in the private evidence, based on #568 `32b334fd`: new framework-free continuous capture primitive/tests/docs/provenance and isolated CMake/CI only. The public GPL source informs trigger/holdoff/ordered-extrema mechanics; fixed prepared source-valued buffers replace pixel arrays and trigger copies. Actual original source is checked privately with a data-only shim; no native host/editor/device is involved. Existing latest-window Scope, broker, audio, UI, packages and Raw defaults remain unchanged. Shared continuous acquisition is a later slice; no fake trigger on sparse UI windows. Win reviews/merges, Claude owns live work, timing remains deferred.

## 14 November 2026 — corrected gate, moving key controls and average primitive supplied

[#566](https://github.com/arieladi/Adi/pull/566) now points to corrected `33c64136`, fast-forward from its original head. Reset/stopped same-rate restart retain adaptive caches and defer signal baseline initialization until processing. Root independently verifies121 fixed records/145 dependencies/ten source/archive identities,207 Debug/Release checks,1,359,872 scalar comparisons and all25 old arrays byte-identical. A causal internal-state witness fails five assertions before the correction and passes afterward; its immediate float output is equal, not an audible/native comparison. The whole-request near-baseline alias predicate remains outside the incremental API and explicitly unclaimed. Draft until corrected-head CI; no native Gate enable or CPU-parity claim.

Draft [#567](https://github.com/arieladi/Adi/pull/567), `52861576`, on #564 supplies opt-in one-band boundary Frequency/Gain/Q motion with exact control cadence and prepared coefficient plans.264 generated checks in Debug/Release, three strict units/four validators, callback0/0 and selected moving/fixed preservation gates pass. Root verifies880 fixed records/ten sources/eleven unchanged implementation files. Redundant control logarithms and repeated identical render events are removed without skipping design-state advancement. It does not yet compose the authored compressor and key bank as a public core; a private actual-core composition proof is next.

Draft [#568](https://github.com/arieladi/Adi/pull/568), `32b334fd`, on #565 supplies an owner-driven binary64 linear-magnitude average primitive only.1,567 checks (1,385 retained+182 new), optimized182 repeat, three strict units/four validators pass. Root verifies52 fixed records/seven sources/eight unchanged inherited numerical/tap/broker/comparison files and15 unchanged delivery artifacts. No broker/UI/default integration or new worker/timer/tap/audio work. #565 is now all21 core/UI green and ready for win. The combined analyzer review package remains immutable for Claude after the ongoing dock round; no local app/native interaction occurred.

**Next ownership:** `mixview/analyzer-stereo-zero-20261114`, an isolated checkout on #565, owns only exact-zero StereoPower lane FFT elision in shared_analysis, focused generated tests and narrow docs. Existing double lane-energy sums identify exact zero after sanitation; no epsilon, additional scan, audio DSP bypass, result/default change or timing claim is authorized. Full-result byte replay and zero/denormal/nonfinite/transitions precede publication. The compressor owner runs private actual-core composition checks, while the Gate owner closes complete-request API semantics read-only. No source edit during a cache build; each owns a separate cache. Win reviews/merges; Claude owns all live tests; CPU timing stays deferred.

## 14 November 2026 — fixed gate lifecycle amendment required before review-ready

#566 `1fb0341d` stays draft, even if its CI passes. Deeper lifecycle review found reset currently clears smoothing caches that must survive a reset; the existing selected renders do not cover that history-sensitive boundary. An isolated parent-based amendment `mixview/g-reset-20261114` is authorized only after same-rate reprepare ownership is traced, with causal evidence and preservation of all25 original arrays/159 baseline checks. Root will review and fast-forward the verified correction into #566; no broken parent is marked ready or merged. Fresh-start/reset-mid-ramp threshold source ordering is still being closed before a new control surface. Current fixed source/evidence is immutable; no live work, new CPU timing or broad parity claim. Win should wait for the corrected head.

## 14 November 2026 — slope and fixed Classic supplied; combined analyzer review package

Draft [#565](https://github.com/arieladi/Adi/pull/565), `3a05380f`, on #563 supplies optional cached Spectrum tilt with exact Flat default, local Frozen reprojection, parent preference/Info/floating behavior and ten-control focus/layout. **1,385 checks/0**, ten strict units/four validators pass; root verifies56 fixed records/15 source identities/eight unchanged numerical/scope/broker/comparison files. A preserved13-check negative reproduces five vector-cache/allocation/math failures; the final unique-array cache has zero Flat/unchanged-frame allocation, strong failed prepare and safe reset. CI explicitly runs the new std-only test. A combined isolated Debug analyzer package and five-part Claude brief are sealed privately for after the current Dock round, superseding the pending palette-only instruction. Compile/link only; original packages/projects/daily installation remain untouched. No audio, extra worker/timer/tap or CPU timing.

Draft [#566](https://github.com/arieladi/Adi/pull/566), `1fb0341d`, on #558 supplies fixed stereo Classic with explicit routing, hold/knee/hysteresis/nonlinear stages, strong refusal/lifecycle and physical-block cadence. Debug/Release159 generated checks/868,352 scalars, callback0/0, three strict units/four validators/independent source review pass. Saved-output gates and initial/forced-dual byte preservation pass; root verifies310 fixed records/10 source identities/102 dependencies. Shared immutable table and common-gain fast path remove duplicate work without output changes. Tiny smoothing uses the source epsilon predicate; preparation refuses directed rounding before table initialization. FTZ/DAZ remain caller-owned, long-tail timing is unclaimed, and native provider/UI/other styles/quality are absent.

**CI:** #562 `25864088`, #563 `f0ee200c` and #564 `0600be7c` are all18 core+3 UI green and now ready for win, unmerged. #565/#566 exact-head CI trails. #555 remains the separate unresolved ARM storage/Ops gate; no blind rerun or fenced edit.

**Next ownership:** `mixview/keyeq-moving-20261114` in compressor worktree starts from0600, owns opt-in one-band/one-lane boundary controls, exact source ramps/cadence, prepared borrowed coefficient plans/prototype cache, generated tests/docs. Existing fixed path/buffers/output remain separate. The candidate's16 Off render/segment comparisons pass; final proof is ongoing. `mixview/spectrum-average-20261114` in analyzer worktree is approved for a new framework-free RT magnitude-average primitive/test/docs and minimal CMake/CI hooks only, after exact precision audit; no broker/presentation/Raw-default change. Gate owner is read-only tracing startup/reset source epochs before a threshold-continuation proposal. Claude owns live work; new CPU timing remains deferred; win reviews/merges.

## 14 November 2026 — All Pass supplied; policy CI green

Draft [#564](https://github.com/arieladi/Adi/pull/564), `0600be7c`, on #561 adds a separate prepared All Pass mirrored-root/bilinear path. Debug/Release118 generated checks, three strict units/four validators and callback allocation/free0/0 pass. Prior static predictions remain byte-identical; new selected fixed-output/coefficient gates pass unchanged. Root verifies1,328 fixed records/nine source/archive identities and13 unchanged implementation files. No existing plug-in/compressor/DFI/primitive change, new CPU timing, native execution or live test. Moving controls are a separate next tier. #561 `2ebc3f3b` now passes all18 core+3 UI jobs and is marked ready, unmerged; runs `43517622960`/`43517622961`. #564 exact-head CI trails.

`mixview/spectrum-slope-20261114` in the private evidence starts from #563 `f0ee200c`, owns optional Flat(default)/+4.5dB/octave Spectrum display preference and cached projection, existing parent/window/Info/floating wiring and matching tests/docs. Raw bins/broker/FFT/comparison/audio are unchanged; Frozen reprojection and narrow responsive/focus/rollback gates precede publication. No new worker/timer, dock selector, per-row LUFS or native analyzer default is inferred. Main-only aggregate loudness stays settled. No overlap with ongoing G Classic core ownership or prior immutable delivery packages. Win reviews/merges; live work stays with Claude.

## 14 November 2026 — endpoint controls and analyzer freshness supplied; Classic core claimed

**Supplied:** draft [#562](https://github.com/arieladi/Adi/pull/562), `25864088`, extends #560's fixed Wide de-esser to full threshold and zero-range controls, preserving filter/classifier/M/S histories. A distinct last-admitted-target helper models scalar admission without claiming host readback or active automation. Debug/Release216 generated checks/1,409,024 scalar comparisons, callback allocation/free0/0, three strict units and four validators pass. Root independently verifies528 fixed records/12 source/archive identities,92 byte-preserved prior predictions and20 new headless processor-only endpoint cases. The latter execute no editor/window/device/timing path. No live UI or new CPU measurement.

Draft [#563](https://github.com/arieladi/Adi/pull/563), `f0ee200c`, retains exact #559 and #557 parents through isolated integration `06b582bb`. Existing shared views now fence explicit Resume/Clear/reshow/replacement admission at newly written source samples, while new compatible views still reuse a valid stopped picture. Frozen pictures stay lease-free; shutdown revokes them. Six suites/1,338 checks, nine strict units/four validators pass;35 causal pre-fix failures are preserved. Root verifies39 fixed records/four sources, six unchanged inherited broker/component sources and six unchanged prior delivery artifacts. No numerical algorithm, extra worker/timer/tap or app package changed. Win must review/merge both parents before the child; no Main/PR merge by this seat.

**CI:** #559 `5218e657` and #560 `0eb0507c` are all18 core+3 UI green and now ready for win. #557/#558 are also ready/green; #561 still trails exact-head CI. #555 remains draft with the previously documented ARM storage/Ops failure; its cause is not established and no further blind rerun or fenced-source change was made. The palette compile/link-only review ZIP and short Claude brief are now sealed privately; the original Dock ZIP/brief remain immutable while Claude tests.

**Next owned slices:** `mixview/keyeq-allpass-20261114` in the private evidence adds a distinct prepared bilinear All Pass path on #561, with root verification pending. New `mixview/g-classic-core-20261114` in an isolated checkout starts exactly at #558 `d40550ac`; own new `mix/gate`, generated tests/docs and minimal `cmake/mix_cores.cmake` registration. Fixed Classic stereo/internal/external-key arithmetic and physical-block cadence come first; broader target clamps are source-audited before admission. Other styles, automation, quality/lookahead and native factory/UI admission stay unsupported. No C/DS source reuse by style name, route invention, #512 edit, live operation or CPU timing. Win reviews/merges; Claude remains the live tester.

## 13 November 2026 — comparison/filter CI green; storage CI handoff

**Ready:** #557 `596d5df9` and #558 `d40550ac` each pass all18 core plus3 UI exact-head jobs and are marked ready, unmerged by this seat. Runs #557 `43508430828`/`43508430785`; #558 `43509340150`/`43509339942`. Their component source/fixed proof is unchanged.

**For win/storage owner, not ignored:** parent #555 `2c4358b1` passes all3 UI and17/18 core legs, but the ARM64 GCC job remains failed. First job `132164273394` segfaulted in unchanged `adi_ops_tests` after the atomicity header (224/225 suites passed). After the parent completed, only that job was retried; new job `132181331994` instead fails unchanged `adi_store_tests` on “the same path is reusable afterwards”, while Ops now passes (again224/225). Cause is not established. Storage/Ops sources and tests are unchanged in this Hold repair; descendant #558 and sibling #557 pass the corresponding whole core matrix. No storage/fenced handler was edited, no warning/test weakened, and no repeated blind retry is claimed as a fix. #555 stays draft until the owner resolves/accepts this exact-head gate. Win still reviews dependencies in order; no self-merge. Private incident retains both job identities/limits.

## 13 November 2026 — shared palette controls supplied

Draft [#559](https://github.com/arieladi/Adi/pull/559), `5218e657`, on #556 supplies46 public palette families plus ADI's exact old default, preview strips/Reverse and per-window parent preference. Info follows; floating analyzers initially copy then retain local lifetime choices. Visible frozen recoloring retains measurement/demand, and paint reads an owner-prepared raster. A common analyzer-control focus guard protects detached/floating controls; reset-on-discard fixes two causally reproduced stale-raster counter collisions. **986 checks/0**, nine strict units, four root validators and independent source review pass. Root verifies49 fixed records/19 source/archive identities plus executed binary/log identities. Exact source pins/full notices accompany data. No audio algorithm/broker/FFT/worker/timer change or new CPU timing; shared-view freshness while another consumer stays live is explicitly a later combined follow-up. Compile/link-only review package preparation is separate; Claude's current Dock ZIP/brief stays unchanged. CI trails; win reviews/merges, no self-merge.

## 13 November 2026 — next invariant key-filter and de-esser slices claimed

`mixview/keyeq-policy-20261113`, an isolated checkout, starts from #558 `d40550ac`. Own new `mix/key_eq` settings/policy/fixed bank, generated tests/docs and minimal `cmake/mix_cores.cmake` wiring. First tier is stopped/fixed base-rate stereo source-derived ordered shape/prototype/anchor policy over the precise filter primitive; moving scheduling, separate bilinear/quality paths and native admission remain explicit later gates. No changes to the sealed primitive or compressor sources.

Independent `mixview/ds-wide-core-20261113`, new the private records, also starts from #558. Own new `mix/deesser` core/control mapping, generated tests/docs and separate-worktree CMake wiring. The bounded first tier is base-rate Wide processing with explicit source/link configuration and genuine reset/restore/classifier-state policies, using eligible preserved output gates. No incomplete DS function is enabled. Shared filter/key-policy deduplication requires strict proof; no cross-owner source edits by inference. No live/native work, new CPU timing, invented device keys or #512 fence changes. Win reviews/merges; Claude's dock review trails independently.

## 13 November 2026 — shared comparison and precise filter components supplied

Draft [#557](https://github.com/arieladi/Adi/pull/557), `596d5df9`, on #556 supplies explicit independent/held spectrum comparison. Per-endpoint identity/calibration/intervals, bounded copied bins, owner-token replacement, local demand release, shutdown and real newly-written-sample resume barriers are explicit. No automatic alignment, reference player, gain/loudness matching or UI wiring. Debug/Release237 unique checks/0, three strict units/four validators and126-configuration generated complete-result byte preservation pass. Root verifies89 fixed records/seven sources. Prepared scratch removes one temporary gain allocation without changing results. CI trails.

Draft [#558](https://github.com/arieladi/Adi/pull/558), `d40550ac`, on repaired #555 supplies an ordinary matched-section solver and double DFI/float section runtime. Unchanged-request cache, strict refusal and precise out-of-line sample/span loops preserve the arithmetic boundary even under a fast caller. Debug/Release42 generated checks/0, zero processing allocation/free, two strict units/four validators and preserved static numerical gates pass. Root verifies1,381 fixed records/six sources and unchanged compressor blobs; forced-ISA compilation is evidence only, never executed. Shape/anchor policy, moving scheduling, separate quality/bilinear graphs and native C/DS/G remain later. No new CPU timing, live/native execution, installation change or self-merge. Win reviews/merges; the policy child continues independently while Claude tests the unchanged Dock ZIP.

## 13 November 2026 — fixed Hold Debug repair supplied

[#555](https://github.com/arieladi/Adi/pull/555) now points to `2c4358b134abefdd07ab1467d895ddcd1bc00b4b`, fast-forward from c756. Minimal constexpr `else` fixes actual Debug C4702; prepared fixed queue storage also fixes a reproduced hidden Debug container-allocation failure while preserving inclusive ring arithmetic and strong failed-prepare continuation. **137/0** generated checks in both Debug/Release, 495,616 scalar comparisons, exact1/2 prepare-allocation assertions and callback allocation/free0/0. Two strict units/four validators/source review pass; original saved-output preservation gates pass privately. Root verified552 fixed records and8 canonical archive/source identities, preserving prior seals. Three post-commit checkout newline conversions are recorded separately. New exact-head CI `43506151695`/`43506151829` trails; win reviews/merges. The filter child starts from repaired2c4358b1. No new native registration, sound/CPU-percentage claim, timing, live work or installation change.

## 13 November 2026 — analyzer/processing continuation; dock CI closed

**Director instruction:** continue the remaining shared processing cores and analyzer modes while Claude tests the supplied dock. Preserve sound and resource efficiency. The live gate trails these independent slices; no local desktop/host/capture work or new CPU timing.

**Dock CI:** #556 `01992652432d31f4ec909599ba9ade6d3d482541` now passes all 18 core and three UI jobs, runs `43499079545` / `43499079980`. Marked ready for win, unmerged by this seat. The sealed Dock ZIP and Claude brief remain unchanged.

**Declared independent work:** `mixview/analyzer-palettes-20261113` in the private evidence, on #556, owns palette data/selector/reverse and software raster lifecycle, preserving the existing ADI default and demand. `mixview/reference-compare-20261113` in separate the private records, on #556, owns a framework-free independent/held spectral comparison model and generated tests/build registration. It makes no sample-aligned waveform, Sync, loudness-match or null claim and adds no UI route or audio work. These analyzer branches are independent until reviewed.

**Processing CI repair first:** #555's actual Windows Debug `/WX` C4702 failure is reproduced. A minimal constexpr `else` repair is isolated on `mixview/compressor-hold-ci-20261113`; fixed Debug compilation passes and its test execution is being diagnosed before calling the repair verified. The mathematical expressions are unchanged. Only after the repair and original audio-preservation gates pass will `mixview/matched-filters-20261113` continue the common coefficient/DFI primitive. Full C/DS/G/native key routing is not claimed complete or enabled. Win reviews/merges; no self-merge.

## 13 November 2026 — optional dock and unregistered fixed Hold supplied

**Dock:** draft [#556](https://github.com/arieladi/Adi/pull/556), `01992652432d31f4ec909599ba9ade6d3d482541`, on #554. Optional right Meters/Phase/Spectrum column starts hidden/Main, retains the separate analyzer tab and persists per-window preferences. Compatible views share domain/tap/cursor/FFT; only Main meters use the existing weak loudness projection. Responsive layout preserves the actual STACK/header rectangle through drag/text/menu capture; hiding/insufficient room releases demand. Failed saves retain frozen pictures, and analyzer-control focus protects against destructive command fallthrough.

Four focused suites pass **957/0** (model614, explicit null-peer Mix View177, software analyzer101, WindowState65); eight strict frontend units, four root validators and independent source review pass. Root verified 33 fixed records plus12 source/archive identities. App/scanner compile/link only; isolated Debug Dock ZIP, exact hashes and five-part Claude handoff with pictures are ready privately. No local native/default-shell/live execution, numerical-kernel change or CPU timing. The package excludes independent #548/#552/#555 and enables no native Carve/Focus/C/DS/G. CI trails this head; win reviews/merges.

**Independent processing:** draft [#555](https://github.com/arieladi/Adi/pull/555), `c7560c71ecf33da5056e9b9bb6edf4838ce58773`, on #552, adds prepared fixed active Hold to the unregistered Clean core. Narrow initial admission is explicit. Zero Hold keeps its specialized old path; bounded queue state and exact float-sample coefficient caching preserve resource/sound requirements. **135 generated checks/495,616 scalar comparisons**, callback C++ allocation/free0/0, two strict units/four validators and final source review pass. Fixed private complete-output/cache-preservation proof is sealed; root verified585 records plus7 sources. It is not native C/DS/G admission or whole-product/CPU parity. No self-merge, daily installation or original project change.

## 13 November 2026 — optional right analyzer dock decided; prior CI green

**Director answer:** optional right dock with show/hide; retain the separate analyzer tab. The active `mixview/analyzer-dock-20261113` child on #554 `e577b0e9` owns compact shared Meters/Phase/Spectrum presentation, explicit Main/Selected, per-window view-state preference/width and responsive header/body layout. Default off/Main. Compatible views share domain/tap/cursor/FFT; no new analysis worker, timer or DSP. Requested versus applied layout is separated through a held STACK edit, while whole-surface hide/tab/detach/minimise keep immediate cleanup. Scope: Mix View/analyzer UI, window-state JSON and matching software tests plus the existing weak Main meter owner wiring. No op/schema/fenced main file edits. Claude alone verifies live flow.

**Independent core continuation:** `mixview/compressor-hold-20261113`, an isolated checkout, on #552 `76ec1072`, owns a fixed Clean post-Hold component with narrow initial positive-Hold admission. Preserve every existing zero-Hold prediction, existing resource guarantees and strict saved-output gates. It remains unregistered; no C/DS/G native availability or limiter-fallback dispatch changes. Native reference research stays private. No new CPU timing or native execution.

**CI closure:** #553 `6920f815` and #554 `e577b0e9` each pass all 18 core plus three UI exact-head jobs, now marked ready for win and unmerged by this seat. Runs #553 `43435574213`/`43435574200`, #554 `43437502275`/`43437502378`. Their source/evidence/review package is unchanged; the previous Flow ZIP excludes the new dock/Hold work. No self-merge or daily installation change.

## 13 November 2026 — per-tool flow supplied with isolated review package

**Supplied:** draft [#554](https://github.com/arieladi/Adi/pull/554), `e577b0e941ec31d30523b23cccb324e00bbdad74`, on repaired #553 `6920f815`. One inspected item enlarges while neighboring items stay compact, preserving existing row fisheye and actual device/page identities. Bounded transitions use the existing clock, retain pointer anchoring and give explicit keyboard focus priority. Paint, canvas hits and drag/text/menu capture use the last complete displayed pose; reentrant callbacks cannot commit an interrupted partial presentation. Common parameter/gesture/undo authority is unchanged. No DSP, analyzer demand, worker or timer added.

**Validation:** clean exact-head **614 model +150 explicit Mix View software checks =764, zero failures**; five owned strict frontend units, four root validators, clean diff and independent final review pass. The full prior focused path executes; a diagnostic candidate's skipped conditional assertions were rejected, then fixture timing/restoration was corrected and guarded before final validation. Root verified 20 fixed evidence records plus seven source/archive identities. Eight transition slots use the existing counted snap policy at saturation; captured row geometry is exact, other rows stop at current model pose. No native/default-shell local execution or CPU timing.

**Delivery:** app compiled/linked only; an isolated Debug Flow ZIP, hashes and concise six-part Claude handoff are complete in the private current checkpoint. The package includes #544/#551 ancestry and existing EQ/L, excludes independent #548/#552, and enables no native Carve/Focus/C/DS/G. Daily install/projects remain unchanged. #554 exact-head CI runs `43437502275`/`43437502378` trail; live flow/pictures remain Claude's. Win reviews/merges; no self-merge. Remaining engine/analyzer work is not called complete.

## 13 November 2026 — explicit empty-channel navigation repair

[#553](https://github.com/arieladi/Adi/pull/553) now points to `6920f815b087276b7e192ab3573eaa3d0eb93a82`. The first CI head compiled on all UI platforms but failed two existing explicit channel-shortcut assertions: With tools hid an empty target. An explicit shortcut now visibly selects All channels only when membership alone excludes an otherwise reachable target, preserving search, pins, folds and project scope and creating no processor. Invalid/eligible targets retain their scope. Callback-bearing focus effects have lifetime guards.

The isolated parent repair passes **581 model checks, zero failures**, four strict frontend units, four validators and independent source review. Four added focused software UI checks await the combined child/hosted gate and are not counted as executed. New exact-head CI is `43435574213`/`43435574200`, pending. Root verified 17 fixed artifacts and six source/archive identities privately. The separate item-focus child is integrating this parent before final validation; no live/native/default-shell local execution, new CPU timing, audio change or self-merge.

## 13 November 2026 — grouped channel view supplied; item focus claimed

**Supplied:** draft [#553](https://github.com/arieladi/Adi/pull/553), `78407d69e35364580dbb9506b525ba6b7a0fd4b7`, on #551. With tools/All channels, stable native membership, full chains/ancestry, fold recovery, Jump/pin/capture refresh and toolbar command ownership pass **569 model +134 software-peer Mix View checks (703 unique), zero failures**. Five strict frontend units and four validators pass. Independent review caught stale Jump indices on structural capture cancellation before publication; the final fix carries pre-mutation track identity and tests deletion, reorder, successor capture and one-shot cleanup. Eight sources/40 fixed evidence records verify privately. No native/live/default-shell path, new CPU timing, DSP change or self-merge. CI trails this head.

**Next item / ownership:** `mixview/item-focus-20261113`, same an isolated checkout, on #553 `78407d69`. Extend existing row fisheye with per-item rectangles/tier and a stable emphasized ItemRef; compact siblings, preserve horizontal/vertical viewport anchoring and freeze full geometry during drag/text/menu capture. Own StackModel/ui_stack and focused model/software-peer tests, with ui_shell seam only if required. Current device/page identities, common edit/undo authority and new membership/toolbar guards remain unchanged. No extra timer/DSP/feed, native editor launch, fenced file or bulk parameter law. Root's private item-focus plan records stationary-pointer, keyboard priority, capture and allocation gates. Win reviews/merges and Claude alone tests live behavior.

## 13 November 2026 — Main readouts and Clean component CI green

[#551](https://github.com/arieladi/Adi/pull/551) `749fd4b1` and [#552](https://github.com/arieladi/Adi/pull/552) `76ec1072` each now pass **all 18 core plus three UI exact-head jobs** and are marked ready for win, unmerged by this seat. #551 runs `43420569228`/`43420569234`; #552 runs `43423036270`/`43423036303`. Source, local gates and fixed private evidence are unchanged. #548 is also fully green/ready. The active grouped-view presentation slice has not yet been published; independent review caught a Jump/capture stale-index issue before release, now fixed through pre-mutation stable identity with deletion/reorder regressions under final validation. No live work, new CPU timing or self-merge.

## 13 November 2026 — grouped-view keyboard ownership guard

The active `mixview/channel-groups-20261113` slice additionally owns a narrow `ui_shell.cpp` command/menu guard with `ui_stack` toolbar focus. Scope/search/row-size/button focus must not fall through from a stale focused-device context to track/device Cut/Delete/Duplicate actions. Native text/choice navigation keeps its local handling; ordinary project Undo authority is unchanged. A software-peer repro and regression accompany the guard. This is not a fenced `src/main.cpp`/op edit or a change to audio/bulk-edit semantics.

## 13 November 2026 — channel-grouped instance view clarified; presentation slice claimed

**Director answer:** the Mix View shows channels with its opt-in functions, grouped by channel (e.g. guitar EQ/Clip/Limiter, vocal EQ/Focus), with channel selection and search like Pro-Q's Instance List. The newly supplied Gemini image is a starting reference, explicitly cluttered; smooth focus/hover enlargement is required instead of every tile being permanently expanded. The private guide retains the exact image identity and old/new reference relationship. This does not authorize every search result as an audio-edit target, a relative/absolute bulk law, reserved slots, per-row loudness, or all mocked modulation/analyzer panels.

**Item:** `mixview/channel-groups-20261113`, existing an isolated checkout, based on #551 `749fd4b1`. Own StackModel/actual-chain presentation membership, matching ui_stack controls, stable search/selection/capture behavior and focused model/software-peer tests. Default channel rows have an actual native function; ordinary inserts remain in their real order inside eligible channels. An explicit all-channel view preserves discovery/add-first-function without hidden device creation. Full project ancestry/source identity is retained; no parallel device/edit/undo authority. Item-level focus emphasis is audited separately before its geometry change. No fenced handlers/schema/main or new DSP/CPU timing/live work. Win reviews/merges; Claude live work trails.

## 13 November 2026 — unregistered Clean compressor component supplied

**Item:** draft [#552](https://github.com/arieladi/Adi/pull/552), `76ec1072c2c1478c0de0388a0eb24d070d0ea5e0`, directly on #548. Framework-free base-rate Clean kernel, Settings/ControlMapping, physical-block/contiguous-segment contract and generated tests. No native factory/controller availability or existing audio path changes. Other styles, quality/OS, lookahead, hold, key EQ, audition and wet/dry are absent; prepared source/link/mode is fixed and unsupported Auto Gain+M/S is rejected. Double I/O uses the float engine with double envelopes and widened output. Strong prepare failure, runtime continuation, pointer preflight/aliases and exact segment ownership are explicit.

**Gates/work:** 96 unique generated checks / 335,872 compared scalar samples / zero failures in standalone and full-project Release; callback C++ allocation/free0/0. Two unique strict frontend units and four validators pass; independent review has no blocker in this bounded tier. Curves are owner-prepared, invariant control work retained, coefficients bounded-cached and identical fully linked envelope work reused. Separate fixed numerical evidence is sealed privately with eight source identities; no private observations/fixtures enter public source/tests. Whole-product sound/CPU parity is not claimed, no new timing or live work, no self-merge. Win reviews/merges after this head's CI.

**Continuation:** #548 is all21 CI green/ready, #551 is a separate 252-check draft with CI trailing. The director's next question is broad-edit target scope (explicit group vs selected vs filtered); no answer is inferred. DEV-05/MX-24 route ownership remains a coordination dependency, not a new director design question. Broader compressor styles/quality, DS/G and full analyzer-product features remain later work; Still stays an ordinary plug-in.

## 13 November 2026 — native EQ serial integration CI green

[#548](https://github.com/arieladi/Adi/pull/548), exact source `7faf25c10cc4595f5ad99899d2e1f6a317b1ab38`, now passes **all 18 core and three UI jobs**, runs `43417010772`/`43417011172`. Marked ready for win, unmerged by this seat. The isolated functional package/source/hashes are unchanged. Live acceptance remains Claude's; no local application launch or new CPU timing. Independent #551 `749fd4b1` is draft with its own CI queued/running; its local 252-check gate does not substitute for that matrix. Unregistered compressor component work continues in its isolated worktree.

## 13 November 2026 — Main meter projection supplied independently

**Item:** draft [#551](https://github.com/arieladi/Adi/pull/551), `749fd4b1511e3e0a5b46fca6f1f4a1ff6621533e`, directly on #544 `632761db`. Meters mode projects the existing persistent Main M/S/I LUFS and held aggregate dBTP into Info/full/floating views, clearly named programme/pre-cue. No new meter DSP/FFT/tap/worker/timer. Weak per-document bindings are revoked before teardown; prepared versus audio-adopted format IDs suppress stale values; local Freeze/Reset never pause/reset the shared Main service. Non-Main/device/other tap sources cannot display Main readings. The numerical DSP block is unchanged and the four fields remain independently timed, not a coherent whole-field snapshot or per-row LUFS claim.

**Gates:** pure SharedAnalysis108, MainLoudness57 and fresh software-peer presentation87 = **252 checks / zero failures**. Five owned strict frontend units and four validators pass; full app compiles/links only. Source/executables and logs are fixed-copy sealed privately; all 33 records and eight source identities verify. No new CPU timing, application launch/live desktop work, daily install change or self-merge. This independent branch is not included in the native EQSerial review package. Win reviews/merges after CI; Claude's live review trails the merged build. Latest main `c88131a8` merges #537/#540 ancestors and does not require rebasing these isolated child stacks now.

## 13 November 2026 — independent compressor core slice claimed

**Item:** `mixview/compressor-core-20261113`, an isolated checkout, based on #548 `7faf25c1`. Implement an authored framework-free base-rate Clean compressor kernel with explicit parameter/ramp/reset/restore/prepare state, key/channel-link handling, generated-signal tests and a separately injectable adapter as the contracts permit. New files under `src/adi/mix/compressor/`, matching tests and narrow CMake wiring only. It is an unregistered component slice: no native Compressor availability until explicit per-kind factory dispatch, complete controller/state and quality/style paths pass. The existing factory's availability guard must not be bypassed or allowed to fall through to LimiterDevice for a newly enabled kind.

**Boundaries:** no imported vendor code, private observations in public sources/tests, host SDK, fenced handlers/schema/main, live desktop or new CPU timing. Existing sound is unchanged because the new core is not registered. Strict numerical/lifecycle checks and callback work/allocation accounting precede review. Broader C/DS/G cores remain later slices; no whole-product/reference parity is inferred from one kernel. Native DEV-05/MX-24 routes still require owner coordination. Win reviews/merges and Claude's live work trails development.

## 13 November 2026 — native EQ serial adapter delivered for review

**Item:** draft [#548](https://github.com/arieladi/Adi/pull/548), `7faf25c10cc4595f5ad99899d2e1f6a317b1ab38`, directly on #546 `abed5098`. The existing native EQ now calls the proven serial backend with only EQ enabled. All 730 IDs/state and common edit/undo paths remain stable. Provider-only absent-key programme fallback preserves the current native law; connected silence stays silent. Authored learning survives stopped reprepare, complete PDC admission stays physical-boundary owned and a Main-only default-empty nonfatal issue reaches the common header/tooltip. No new native Carve/Focus controller/route availability or reserved slot is introduced.

**Gates/delivery:** nine selected Debug MSVC W4/WX suites / 1,524 checks / zero failures; 248,832 exact active authored-EQ matrix pairs plus spectral-sensitivity, continuity, PDC and controlled failure checks. Tracked callback C++ allocation/deallocation zero. Six strict changed frontend units and four validators pass. Fixed copied proof and isolated hashed Debug review application/ZIP/Claude handoff are complete privately. No application was locally launched. The analyzer resource/Main-readout branch is separate and is not falsely included in this package. New CPU timing remains deferred, and live testing stays with Claude.

**Review state:** #545 and #546 now pass all 18 core plus three UI CI jobs and are marked ready; no self-merge. #548's own runs `43417010772`/`43417011172` are in progress. Win reviews/merges in dependency order. Canonical DEV-05/MX-24 tap-schema/layout/lifecycle ownership coordination remains open independently of #512. Still remains an ordinary plug-in only.

## 13 November 2026 — Main-only analyzer meter projection claimed

**Independent item:** `mixview/main-meter-readout-20261113`, the private records, directly on green #544 `632761db`. Add read-only Main M/S/I LUFS and held aggregate dBTP to Meters presentation, consuming the existing Session Main measurement. Info/full/floating reuse the same plain-value renderer; visible/unfrozen actual Main/Post-Mixer only. Source label names Main programme before cue/metronome. It adds no DSP kernel, analysis tap, FFT, worker or timer, and does not reset/pause shared Main measurement through local analyzer controls. Default Spectrum and other-source peak/RMS remain unchanged.

**Owned files:** `ui_analysis.hpp/.cpp`, `ui_main.cpp` safe owner binding and focused existing software-peer analysis tests. SharedAnalysis/resource files and all native EQ/provider/status paths remain with their existing slices. The present Main service is older N13; this is a projection of its existing definitions, not a substitute for engine-owner ADR-0219 migration or a coherent per-sample snapshot claim. New CPU timing remains deferred; no live desktop operation. Win reviews/merges independently after the focused gates.

## 13 November 2026 — native EQ serial-backend integration claimed

**Item / ownership:** `mixview/eq-serial-native-20261113`, same an isolated checkout, directly on #546's `abed5098`. Connect the proven serial backend to the existing EQ-only native provider while retaining all 730 IDs/state, common edits/undo, authored learning, mono/stereo float/double and physical PDC. Carve/Focus controls and routes remain unavailable. Provider-only programme-as-key compatibility preserves the current native absent-bus law without mutating its authored external toggle; connected silence remains a true silent key. Configuration readiness is asynchronous, with old audio retained until complete admission.

**Common seam claimed:** a default-empty Main-only nonfatal `DeviceInstance::processingIssue()` view, forwarded through the EQ provider and common ParameterFeed/device header. It exposes a parked configuration failure without throwing from the UI pump, marking the device unloaded, disabling edits or changing audio. Existing providers remain empty by default. Own files: `eq/Backend.*`, `eq_processing.hpp`, `mix_eq_host.cpp`, common `device_model.hpp`, `parameter_feed.*`, device-header presentation, focused native/feed/UI tests and build wiring. No fenced handlers/schema/main, plugin SDK factory, new parameter IDs or automatic corrections.

**For win / engine:** refreshed DEV-05/MX-24 audit confirms no assigned device-key implementation branch and no canonical source-tap side table. #512's ops fence is separate from win's XC-15/R-c format placement. Please coordinate that placement and common owner-prepared key layout/source-lifecycle metadata; merely merging #512 will not create keys. This seat proceeds with the native EQ-only work meanwhile, never substituting MX-30 analyzer cursors for key audio. Still remains an ordinary plug-in by the director's decision. Live testing stays with Claude; new CPU timing remains deferred.

## 13 November 2026 — Still stays an ordinary plug-in

**Director decision:** Adi chose “Keep Still as an ordinary plug-in for now.” No native Still function, reserved slot or EQ page is added. Existing ordinary chain use and the future CLAP format remain in scope. The private decision guide/roadmap are updated; win assigns any ADR follow-up. This resolves the placement question and does not block the shared processing/analyzer or canonical device-key integration.

**Continuation:** exact-head #545/#546 CI is being checked before the next native adapter slice. The seat audits the actual device-key ownership seam and EQ-only integration of the already-proven serial backend. Existing IDs/state/learning, common edit/undo, physical PDC and honest unavailable Carve/Focus pages remain requirements. No product change follows from the Still choice itself. No local live desktop work, new CPU timing or self-merge.

## 13 November 2026 — asynchronous serial-chain/page-selection slice supplied

**Item:** draft [#546](https://github.com/arieladi/Adi/pull/546), `mixview/eq-chain-adapter-20261113`, `abed5098bb7ba8a36d507544e15ad88537a3207c`, directly on #545's `83e3fad6`. Eleven files: standalone Backend, Core lifecycle/work metadata, group-local selection UI and corresponding tests/CMake. Audio alone requests/admit/mirrors complete PDC; Main schedules one lazy owner from atomics; worker alone prepares. Ordinary scalar edits schedule zero owner work. Stopped reprepare retains authored EQ learning, with explicit failed-closed recovery at its fallible in-place commit boundary. Metadata-backed pages replace placeholders only when real metadata exists; Focus node selection is independent of EQ bands and Carve globals stay visible.

**Gates:** eight selected Windows Debug suites / 851 checks / zero failures; final changed Core119/backend84 after the request-publication guard, software-only UI59/functions43; six owned strict Clang units and four validators pass. Backend compares46,080 active authored-chain samples with zero guarded callback allocation/deallocation. Separate real allocation-failure/publication-interleaving probe15/15 and independent concurrency review pass. Fixed copied artifacts/source are sealed privately; earlier mutable cache identities are explicitly historical, not falsely immutable. Hosted CI is now running (`43411181397`/`43411181428`) and remains a gate. #545 final-head CI also runs with no new known failure; #544 is all-green/ready. Win reviews/merges, no self-merge.

**Integration boundary:** existing native factory, EQ IDs/state, route availability and installs are unchanged. Actual controller/state extension, canonical DEV-05/MX-24 key width/source/route lifecycle, native registration and live tests are still required before Carve/Focus pages become usable. The routing coordination request above remains open; no fenced handler/schema/main file is touched. New CPU timing remains deferred and no local desktop action occurred. The director's outstanding Still placement choice is recorded separately; no Still function is invented meanwhile.

## 13 November 2026 — analyzer resource closure ready; configuration owner/lifecycle gates

**#544 ready:** `632761db`, all 18 core + three UI jobs pass (`43406307227` / `43406307411`). Marked ready for win, unmerged. Its five-file scope and private numerical/resource evidence are unchanged.

**#545 CI follow-ups:** current `83e3fad6`, correcting only GCC test indentation and const-reference range warnings after initial `914ac214`. Processing source is unchanged. Local 639-check gate passes, final composition target reruns 93/0; current-head hosted CI remains running. Old failed runs are not relabeled. Win reviews/merges after exact-head green.

**Child adapter continuation:** a separate `eq_chain::Backend` now keeps Main/worker/audio duties distinct: audio alone publishes requests/admission/complete-PDC mirror; Main only relays atomics and wakes one lazy owner; worker alone builds configurations. Ordinary scalar automation schedules no owner work. Stopped reprepare retains the authored EQ object/histograms, with staged failures preserving the old chain and a final in-place allocation failure explicitly failing closed. Component gates pass (Core119, backend84), including actual three-actor scheduling and zero callback allocations; private actual-allocation-failure probe11/11 and independent source review pass. Page-specific EQ/Focus selections and metadata-backed pages are authored; full software-only UI build is still running. The existing native factory/key availability is deliberately unchanged pending the actual controller/route seams. No new CPU timing or local desktop actions.

## 13 November 2026 — Focus/composition and analyzer resource slices published

**Processing:** draft [#545](https://github.com/arieladi/Adi/pull/545), `mixview/focus-core-20261113`, `914ac214e49c9a97ba48aa09f9e4807d1d2ca4cb`, stacked on #543. Consistent Focus settings/preset recall and independent EQ → Carve → Focus are implemented as framework-free cores. Immutable full plans cover enable flags, kernel tokens, component/total PDC and original-key delay; same-total repartition waits for complete readiness. Disabled resources are lazy, off acknowledgements guard owner resets, scalar controls remain live, callbacks allocate/free no storage. Validation: strict MSVC five suites / 639 checks / zero failures, six owned Clang frontend units, four validators, independent concurrency review. No native Carve/Focus availability, reference-wide/perceptual parity or new CPU percentage is claimed. Hosted CI is running and remains a gate.

**Analysis:** draft [#544](https://github.com/arieladi/Adi/pull/544), `mixview/analysis-resources-20261113`, `632761db5fc9dc6d2515c052a47ef0a3b1ddae72`, separately stacked on #543. Lazy FFT resources, idle-source work exclusion, shared immutable history and actual-rate negotiation pass 162 targeted checks and exact authored-result comparisons. The aggregate 64 MiB reservation ceiling covers immutable Column-bin payload in the application service, including frozen readers, not all process memory. Hosted CI is running. #542/#543 remain all-green/ready; win reviews/merges, no self-merge.

**Next item / ownership:** `mixview/eq-chain-adapter-20261113`, the private records, based on #545. Bounded next work: authored-EQ learning continuity across stopped reprepare, a demand-driven configuration-owner/atomic advertised-PDC relay, page-specific band/section selection, matching tests/build wiring. Existing EQ IDs/edit/state/undo stay stable; Carve/Focus remain honestly unavailable until real keys and controller wiring exist. The UI page selector, new eq_chain Backend and Core continuation paths are claimed by this seat. Existing source adapter is not replaced before its continuation gates pass.

**Owner coordination requested for DEV-05/MX-24:** device keys need canonical routing tap storage, destination device identity, logical mono/stereo key width and route-lifecycle epoch; current NodeIo only supplies main width and summed key pointers. The private audit/proposal is complete. Please assign/coordinate the canonical schema/tap/handler and graph-route work with this seat before those files are edited. No analyzer cursor is substituted for audio routing. #512 ops/main/changeset fences and format ownership remain untouched. No director redesign is needed for this existing decided routing contract; Quick Kick attachment stays separate. All live work remains Claude's; new CPU timing is deferred.

## 13 November 2026 — consistent Focus settings decided; aggregate processing and analyzer resources continue

**Director decision:** Focus FIR uses consistent current settings and preset recall. Frequency/Q jointly define both extraction paths; no hidden knob-order state is carried into the product. Ordinary active-stream overlap remains distinct from settings consistency. Independent EQ → Carve → Focus enables and manual Apply remain settled. The private decision guide/roadmap retain the answer; win assigns ADR numbers.

**Parent review ready:** #543 `ff8acc8b` now passes every exact-head core/UI CI job (18+3), is marked ready for review, and remains unmerged. #542 is also fully green. Win reviews/merges in dependency order; no self-merge or daily installation change.

**Processing continuation:** `mixview/focus-core-20261113`, an isolated checkout, owns the framework-free Focus core/tests, prepared EQ capacity/request/hold-admission APIs and new `src/adi/mix/eq_chain/` facade. Review found and fixed wrong-PDC acceptance, requested/prepared frequency mixing, dormant delayed-media replay and foreign-context collisions. The generated policy/lifecycle gate is 96/0; serial integration tests are still in progress. Same-total child offers must not admit before the aggregate plan; disabled Focus stays unprepared, requested key history warms before downstream admission, and whole-stage reactivation resets on the owner after off acknowledgment. Source/reference evidence remains private, and no native Carve/Focus page/route is claimed complete. FIR scheduling/resource and CPU gates remain explicit.

**Independent analyzer slice claimed:** `mixview/analysis-resources-20261113`, the private records, based on #543. Own files `ui/shared_analysis.hpp/.cpp`, `juce/ui_analysis.cpp`, `test_shared_analysis.cpp`, `test_ui_shared_analysis.cpp`. Lazy spectral planning, source-progress/dirty scheduling, immutable charged history and actual-rate history negotiation; existing numbers/defaults/128-column behavior are preserved within the admitted budget. No new spectrum UI/settings or processor edits. #512 fences and format ownership remain untouched. No live desktop work or new CPU timing; Claude live testing trails these slices.

## 13 November 2026 — Carve/key core slice supplied; Focus configuration and device-key continuation

**Item:** [draft #543](https://github.com/arieladi/Adi/pull/543), `mixview/unmask-cores-20261113`, current `ff8acc8b0376eeb816715e6d9620fbc2a9666810` (initial `2e861b26`), based directly on #542's `a0548d3c`. Eight files: authored framework-free Carve, reusable aligned-key transport, generated-signal tests and CMake wiring. Explicit independent key planes survive mono-main layout, delayed disconnect tails, nonuniform callback slices and an in-place upstream main writer. Disabled processing skips work; inactive contributions release and reach exact dry. This core slice does not enable the still-unconnected Carve/Focus pages or invent a device route.

**Gates:** standalone CMake/MSVC strict component build: 2 suites / 129 checks / zero failures (78 Carve, 51 key), guarded zero C++ callback allocations/deallocations. Strict Clang diagnostics/frontend gates and four repository validators pass. The initial hardened-GCC CI caught a signed chained-zero-assignment warning; `ff8acc8b` separates the assignments with no arithmetic change, and the 129 checks pass again. Current core/UI runs `43373097497`/`43373097531` trail this log; do not treat the old failed leg as passed. No CPU timing, local desktop/input/capture/native host, installed plug-in or daily-install change. CI must pass independently before win's merge; the draft stays separate from Focus work.

**Parent correction:** #542 `a0548d3c` removes a copied pure publication getter that allocated on unchanged Linux frames. Immediate SafePointer/epoch and interaction End/destruction guards remain. Its refreshed isolated package again passes 19 selected suites / 5,055 checks / zero failures; exact-head CI is now fully green: 18 core and 3 UI jobs (runs `43370094004` / `43370094015`). Private handoff/package manifest are refreshed; original audio/extraction seals are unchanged. Win's merge/review and Claude's live review remain separate.

**Next branch:** `mixview/focus-core-20261113` in the same isolated worktree, based on #543. Focus keeps complete immutable offers until physical admission, including equal-latency generations; bounded CAS-leased mailbox publication coalesces the latest unbuilt state. IIR-only requests avoid unused FIR planning. A remaining audible compatibility choice is with the director; native admission and state are not claimed complete. Shared analysis suggestions remain manual.

**For win / device-key seam:** the seat is auditing DEV-05/MX-24 next. Stored routing already permits a device endpoint, but the planner rejects it, the realizer's nonzero routing ID means a send, and a device-key history needs more than a track pair. Exact Session device nodes and audio tap interfaces exist. Direct device deletion also needs reversible polymorphic route/tap cleanup. No schema/ops registration or fenced handler is changed yet; a prepared captured helper may avoid the #512 fence, but tap storage/format ownership must remain coordinated. Analyzer taps are not key routes. Win reviews/merges the stack; no reserved slots return.

## 13 November 2026 — independent EQ → Carve → Focus decided; unmasking cores continuation

**Director decision:** EQ, Carve and Focus are independently enabled in fixed **EQ → Carve → Focus** audio order. All may run together. Separate pages and manual application of analysis suggestions remain settled; selecting a page is view-only. The private decision guide/roadmap retain the answer. Win assigns any superseding ADR; no reserved slots return.

**Next item / ownership:** `mixview/unmask-cores-20261113`, an isolated checkout, based on `efa80a06` (#542). The seat implements authored framework-free Carve/Focus processing from the completed private contracts, validates against preserved offline evidence, then composes them with the canonical EQ through existing common device/parameter/undo/PDC authority. Key alignment, no-key release, complete structural publication and disabled-stage inactivity are explicit. New core/provider/composition files, corresponding tests/build wiring and page enable metadata are in this slice; native device-key routing still depends on DEV-05/MX-24, not analyzer taps. The #512 ops/main/changeset fence remains untouched. Exact controls are not advertised as working before their actual core/route exists.

**Parallel gate:** #542 CI is checked/fixed in its existing worktree, separately from this child. Any targeted parent fix is carried forward before publishing the child. Win reviews/merges in dependency order; no self-merge. Live work remains Claude's and trails development; new CPU timing remains deferred. No local desktop/native host/capture attempts.

## 13 November 2026 — native EQ integration ready for review; separate pages

**Item:** [#542](https://github.com/arieladi/Adi/pull/542), `mixview/eq-pages-20261113`, current `efa80a06026bcdd129a8585828b3e8dbb97aed0b` (integration `5a664f37`, portability follow-up `efa80a06`). Stacked on #541, which depends on #537/#540. Win reviews/merges in order and retargets the child after #541 lands. No self-merge. Parent #541 is fully green; this new head's CI is still running and must pass independently.

**Director decision implemented:** separate EQ/Carve/Focus pages; analysis suggestions apply manually. The real native EQ now uses the authored ADI-Q core directly (24 bands, 730 stable processing controls, mono/stereo float/double). Selected-band/section metadata, named menu choices, band-qualified parameter names, stable authored selection, common exact-runtime gestures/state/undo and callback-safe reconciliation are wired. Carve/Focus explicitly remain unavailable until actual cores/key routes exist; no fake Apply control or automatic correction. No Carve/Focus audio order is inferred; that director question remains pending. C/DS/G/full analyzer settings remain later work.

**Engine fixes/limits:** a pending Spectral latency offer no longer restores stale prepare-time band topology or freezes unrelated edits. Redundant same-format native Prepare without release retains live EQ history; explicit release/rate/block-size changes retain canonical preparation. No imported DSP math/precision changes. Side Link stays read-only/off, and linked-state recall is rejected atomically until compound edits join the common authority. Learned histograms stay transient as in the existing processor. Core preparation is owner/stopped; no concurrent same-Core prepare or universal full-rebuild equivalence is claimed. New Highway 1.4.0 dependency is pinned/provenanced; imported source stays distinct from owned strict-warning seams.

**Validation:** final Windows x64 Debug MSVC owned-code `/W4 /WX`, JUCE 9.0.5: **19 selected suites / 5,055 checks / zero failures**, including real EQ/direct-core audio, band-24 placement/common undo, physical PDC, both L stages, software-peer root destruction from End, and ordinary panel regressions. Four validators and diff checks pass; owned Clang frontend checks pass. Private authored-source proof: 666 structural + 25 lifecycle cohorts, 13,041,152 exact sample pairs, 419,712 exact learned readouts; 85 imported DSP/license files unchanged; callback C++ allocations/deallocations zero. Categories/limits are explicit in the private receipts, not public reference tests. The two causal regressions were reproduced before their fixes. Initial hosted GCC indentation and ARM empty-RAII warnings are fixed in efa80a06 with whitespace/`maybe_unused` only; final local gates were rerun. Hosted CI remains a separate gate.

**Delivery:** isolated hashed Debug review ZIP and targeted Claude handoff are complete. The director's private the private records and `EQ-DELIVERY-20261113.json` record exact source/exe/ZIP/log identities and limits. Current brief is workspace `outputs/ADI-Q-MixView-EQ-20261113-CLAUDE-RETEST.txt` (DAW native EQ, not an ADI-Q VST update). Standalone plug-ins, daily install, main checkout and #512 fences are untouched. Live work remains solely Claude's; CPU timing remains deferred. No local native editor/host, desktop input/capture or CPU collection occurred.

## 13 November 2026 — EQ page decision recorded; next native EQ slice

**Director decision:** separate **EQ / Carve / Focus pages**, with suggestions applied **manually**. Page changes are presentation only; a conflict display never writes audio settings. No Carve/Focus audio order is inferred. The private decision guide and standing roadmap now retain this answer; win assigns any ADR follow-up.

**Item / ownership:** `mixview/eq-pages-20261113`, an isolated checkout, based on `2a73e9e8` (#541). The seat connects the frozen authored ADI-Q core to the existing DeviceInstance/parameter/state/PDC authority, with practical selected-band pages and honest unavailable Carve/Focus content until actual engines and DEV-05/MX-24 routes exist. Own paths: new `mix/eq`, native EQ host/provider, generic appended descriptor band metadata, page presentation, matching tests/build dependency/provenance wiring. No reserved slots, automatic corrections, parallel undo authority or #512 fence edits. Win reviews/merges. The existing #541 review build is not modified by this slice.

**Prior CI follow-up:** #541 is now fully green. After both parent runs finished I retried the two macOS capacity cancellations, preserving successful legs. The replacement macOS JUCE/core job `131546282566` and GUI job `131546295036` both passed. Win may review/merge #537 → #540 → #541; no self-merge.

**Verification limits:** live tests trail development and stay with Claude. New CPU benchmarks remain deferred. This slice uses strict authored-engine comparisons and peerless component tests; no local host, native peer, desktop input or capture.

## 12 November 2026 — Clip → Limiter/functions/shared analysis ready for review

**Item:** [#541](https://github.com/arieladi/Adi/pull/541), `mixview/functions-analysis-20261112`, source `2a73e9e8d2191d91902b0d39e759933a756076bc`, ready for review. Depends on ready/green foundation #537 and tap leases #540; merge in order. Commits `ec06d919` (shared authored engines), `3ac60208` (functions/analysis/PDC), `e6aecba2` (portable noinline annotations), `2a73e9e8` (strict warnings on owned sources, not JUCE modules). Win reviews/merges; no self-merge. #512 fences remain untouched.

**Result:** independent Clip → Limiter pages implement Adi's explicit choice. Both stages can run together; page selection does not change audio/enables. Real device-area function tabs/+ and movement/removal share the authored chain, parameter feed, gesture and journal authority. Export policies use the same undoable configuration path without becoming automatable. Five basic analyzer modes share a process-wide demand-driven worker and MX-30 leases/cursors. Unported EQ/C/DS/G remain visibly unavailable; no dummy enabled DSP, reserved slots or fabricated device key route.

**Engine follow-up:** complete PDC plans now admit actual main/side/dry targets and node/arrival/event/tap metadata at a physical boundary before transport queries. Capacity changes retain old audio until real history is ready. Broad stress testing caught a ready-history oscillation: zero-delay fast paths forgot a ready ring while peers warmed. Positive warm targets now persist until the whole plan commits, with a deterministic staggered-history regression. This replaces immediate partial retap application and is explicit for engine review. Unsupported full-state recovery also requests proper reprepare; oversized state versions are rejected without mutation.

**Validation:** Windows x64 Debug MSVC `/W4 /WX`, JUCE 9.0.5: **37 selected suites / 7,626 checks / zero failures**; five repeated concurrent-worker runs pass. Four validators and diff check pass. Strict Clang frontend checks pass. Frozen authored L: 266 audio + 40 layout + 32 isolation cells, 18,546,688 exact sample pairs; all 596 raw files remain unchanged after the annotation fix. Frozen authored Clip: 144 cohorts / 507,840 exact channel-frames. Public Clip 415/0, serial composition 948/0, Session pipeline 17/0, PDC 88/0; real-backend headless split probe 25/0 with zero audio difference/callback allocations. No local native window, desktop input/capture, host UI or CPU timing was attempted.

**CI:** all regular/hardened Linux GCC/Clang/ARM64 and Linux UI gates pass. Windows jobs still trail this log. Both macOS jobs were cancelled before any runner/step started: hosted ARM64 runner capacity, not a compile failure. Exact 2a73 parents: core run `43251701094`, UI run `43251700984`; cancelled Mac jobs `131299100907`, `131299163497`. Individual retry returned HTTP 403 while parents are active. **After each parent finishes, retry only its cancelled Mac job and require its pass before merge**, preserving successful legs. Do not interpret a capacity cancellation as Mac verification.

**Delivery / pending:** an isolated hashed Debug functional review package and concise Claude brief are prepared privately; hashes, selected-test logs, scope and next questions are in the director's the private records and `FUNCTIONS-DELIVERY.json`. All live tests stay with Claude and trail development. CPU timing remains explicitly deferred. The sealed EQ component/orchestration extraction remains unregistered/untracked and absent from #541; its native factory/UI and learned-state serialization remain next work. The director's EQ/Carve/Focus/manual-proposal presentation question is unanswered; no automatic audio correction is inferred. C/DS/G/FUSE, full analyzer settings, Still placement and standalone wrapper migration are not claimed finished.

## 12 November 2026 — function and analysis continuation in progress

**Item:** `mixview/functions-analysis-20261112`, based on main `7aeeb098` plus the foundation PR #537 (merge `ae6cd083`). The director explicitly asks us to continue beyond the separate live gate. Win reviews and merges each slice. The private decision guide requested by the mission is written; it separates settled ADR-0237 rules from the remaining director choices. Adi chose independent **Clip → Limiter** pages and explicitly confirmed that both must run together, clipping first.

**Cross-lane ownership declared:** device-area opt-in function tabs/+ and same-chain movement in the window; one shared analyzer interface and process-wide demand-driven scheduler; MX-30 source leases, independent cursors, device input/output capture, timestamp/generation metadata and callback-safe storage retirement in `engine/{scope,session,graph,host,process}`; extraction of the existing ADI limiter arithmetic into a framework-neutral core and its normal DeviceInstance adapter. These paths are coordinated within the Mix View seat. No reserved processor slots, parallel edit authority or new control/catalog ops. The #512 fence remains untouched.

**Verification boundary:** strict headless audio comparisons and synthetic peerless component tests will precede review. Live interaction/capture remains exclusively with the director's Claude session. New CPU timing remains deferred at the director's request; this item will report structural demand and audio invariance checks, not invent CPU parity numbers. Private source snapshots, measurements and reference research remain outside public sources/tests.

**Review slices:** foundation [#537](https://github.com/arieladi/Adi/pull/537) and callback-pinned tap leases [#540](https://github.com/arieladi/Adi/pull/540) have green CI and are ready for win's review. #540 explicitly depends on #537. No self-merge. The extracted Clip/Limiter/serial components are committed as `ec06d919`; their native function/pages/analyzer/configuration integration remains under local verification before its own PR. Basic analyzer modes are Spectrum, Scope, Meters, Phase and Spectrogram; this is not a claim that all future reference-product modes exist.

**Audio evidence:** frozen authored ADI-L comparison: 266 extraction audio cells / 18,546,688 exact sample pairs, plus 40 layout and 32 meter-isolation checks. Frozen authored ADI-Clip comparison: 144 cohorts / 507,840 exact channel-frames. Public Clip and serial composition contracts pass 415 and 948 checks respectively. Real Session integration passes independent pages, common gesture/undo, summed latency and explicit export quality. The full offscreen shell passes 1,294 checks; no native peer or audio device was opened. These are extraction/regression results, not new third-party or CPU parity measurements.

**Engine follow-up being fixed before final integration review:** an owner-side in-place latency retap can currently change compensation targets and analyzer stamps midway through a physical callback, before a native child changes banks. A private deterministic split-callback probe reproduces this without desktop work. The follow-up will pin actual delay targets, growth admission and metadata coherently at the physical boundary, with no callback allocation/SDK queries. It is separate from the already-green tap lease PR. A prepared unsupported-state recovery edge is also under correction. Export still consumes stored project state; a future export UI must capture live runtime continuation explicitly.

**Next invariant core:** ADI-Q extraction remains unregistered work in `src/adi/mix/eq`; no dummy EQ processing tab is enabled. Its typed-controller/spectral and orchestration comparisons pass selected frozen-authored matrices. The native EQ/unmasking presentation choice is pending with the director; C/DS/G/FUSE and the larger analyzer product feature set are not claimed implemented.

## 12 November 2026 — actual-chain foundation ready for review

**Item:** `mixview/stack-foundation-20261112`, current commit `cae3c61e3a1ac18c3ff7754355290619c8dbf179`, based on main `e5baefec`. Draft PR [#537](https://github.com/arieladi/Adi/pull/537). Initial foundation `b7c0fe05`, portable publication follow-up `a62f8257`, explicit UI CI coverage `9db1d58a`, explicit coordinate casts for Clang `cae3c61e`. The director directly authorized connecting StackModel to actual chains and visible Mix View, followed by shared analysis/processing integration. This is the foundation slice, not the completed unified DSP feature. Win reviews/merges; no self-merge.

**Result:** STACK now uses the existing StackModel for actual-chain rows, geometry, hit/navigation/selection, filtering, pins and retained targets. It reuses DevicePanelView and ProjectDocument/ParamOps for device commands, parameter editing, gesture ownership and undo. Runtime-backed publication stamps prevent stale callbacks from writing a replacement. Hide/teardown/rejection/deletion/format interruption and cancelled asynchronous menus have explicit cleanup. Empty tracks receive no reserved processor slots. Compatible Main spectrum consumers in Info and OVERVIEW share one document-owned analysis result/transform and release their demand when hidden.

**Cross-lane paths for review:**

- Engine: one hunk in `src/adi/engine/param_ops.cpp`, checking detached runtimes before their own capture barrier so an interrupted owner can retire. No graph, routing, host SDK or DSP algorithm change.
- Window: `src/adi/ui/{stack_model,parameter_feed,project_document,shared_analysis}`, visible `ui_stack`, `ui_devices`, shell/Mix View/floating/main wiring and their tests. There is one model/runtime and one existing edit authority, not a parallel device chain or undo mechanism.
- Win/build: stable JUCE 9.0.5 pin (`d60b7a78`) in fetch script/docs, isolated CMake dependency-root support and matching fake-peer signature. `.github/workflows/ui.yml` explicitly builds/runs StackModel/shared-analysis/shared-spectrum alongside existing UI tiers. Shared main checkout/dependencies remain unchanged.
- The #512 fence (`ops*`, `changeset*`, `src/main.cpp`) is untouched. Native reference observations and private research stay outside public sources/tests.

**Validation:** Windows x64 MSVC 19.44 `/W4 /WX` Debug and Release compile. Ten targeted suites pass **3,549 checks**; focused null-native-peer Mix View subset **117/117**. Full offscreen UI goldens pass unchanged. Schema, ops, Pd and CI validators pass; diff check clean. Compiled source-copy mutants reject stale stamp admission, false latency, stale End filtering and cancelled-menu actions. No product source was planted. Full repository `tools/test_all.sh` and the remote CI matrix have not been run locally; draft remains for cross-lane review/CI and the separate live gate.

**Portability follow-up:** hosted macOS compilation caught libc++ lacking atomic shared_ptr specialization. Result publication now uses a separate UI/worker mutex and pointer swap. No FFT, old-result destruction or audio callback takes that critical section. Independent lock-order review passed, and all ten targeted local suites passed again after the fix (3,549 checks). Remote CI is still a separate gate.

Strict Clang also required two explicit int-to-float mouseExit bounds conversions; semantics are unchanged. Focused Mix View reran 117/117 after that patch; independent warning audit found no further conversion/sign issue. Final Release package pins the current commit. Remote CI/live acceptance remain separate.

**Live/CPU state:** review package and a targeted handoff are prepared privately for the director's Claude tester. Codex has not locally launched ADI.exe, a native test host or popup, attempted desktop input/capture, or collected CPU measurements. The repository's existing hosted Windows CI has its own hidden-window smoke; that does not establish live interaction acceptance. CPU collection remains explicitly deferred by the director. Headless/offscreen correctness is not called live parity or CPU parity.

**Next integration / non-blocking boundaries:**

- The first analyzer targets Main only: PostFader/Mid/Hann/1024 with stereo peak/RMS. Selected-track following, comparisons, the complete shared analyzer suite and movable native function tabs remain later slices.
- MX-30 owns device tap endpoints, independent gapless cursors, negotiated history and safe tap-storage retirement. Current ScopeTap can retain an old sample rate; the adapter honestly marks that source unavailable after a rate change. Safe replacement is needed before removing this restriction.
- DEV-05/MX-24 own compensated device-specific key routes. The UI does not simulate missing sidechains.
- Unified opt-in EQ/unmasking, C, DS, G and L/Clip cores must enter the same Session nodes and parameter/undo authority. Still placement remains a director guide question. Existing ordinary devices continue processing unchanged through Session/Graph.
- Pins/search/row-size state currently lasts for the window lifetime. Native editor and visual interaction acceptance await Claude's report before claiming them verified.

Public implementation scope is in `docs/MIX-VIEW-FOUNDATION.md`. Next work follows ADR-0236/0237, keeping analyzer demand separate from processing lifetime and introducing no reserved slots.
