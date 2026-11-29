# Held stream: plug-ins on another computer (DEV-27)

**This chain lands only when the director says so.** Chain `held/server-chain`; this log on
`held/server-log`. No pull request is opened for either.

The director named the mission on 28 November: "audiogridder in adi and server". PLAN row DEV-27,
ADR-0261 d20 (it must stay carried). It continues the engine seat `server` (its log is
`collab/seats/server.md` on `origin/seats/server-log`; its code is `origin/seats/server-chain`,
checked on Windows by `origin/wincheck/seats/server-chain` and with libc++ by
`origin/libcxx/seats/server-chain`). The study is `docs/ENGINE-PLUGIN-SERVER.md` on the chain.

## The gate

1. A plug-in hosted by a server plays as a device through ADI's player.
2. A project with such a device, opened without the server, loads the plug-in locally.
3. Never a socket on the audio thread.
4. An offline render waits for the server and fails by name.

Everything testable on one machine with a server on loopback is in reach. What needs two machines is
said plainly in its row.

## How this stream works

- Base: `origin/land/basics-1128c` until it is an ancestor of `origin/main`, then `origin/main`. Merge
  the newest base into the chain before each push.
- Builds and tests run on the project's build PC, slot 19, through `slot.sh` (MSVC Debug, warnings as
  errors). Linux GCC/Clang and macOS run later in CI.
- The five validators run before each push.

On 29 November the Linux workspace had no route to build PC slot 19. The
native Windows checks below use GitHub's Windows runners and an isolated
verification branch. The checks select the exact source commit and require
MSVC `/WX`. The landing chain carries the application and tests.

## Rounds

| Round | Item | Chain head | What changed | How it was proved | State |
|---|---|---|---|---|---|
| 1 | Chain made | `2df6b6502` | `held/server-chain` = base `land/basics-1128c` at `16064c0a6` + `seats/server-chain` at `bc7877193` (which already holds its wincheck `321ea3fb2` and libc++ `5cce04174` branches). No conflicts. The base already carries the control seat's `control/agent-chain` (AGT-02 project UUID writer, AGT-03 consent ledger), which the server seat was waiting for. | Five validators pass. MSVC Debug /WX on slot 19, mode `all`: core built; 300 of 302 core suites passed, 1 skipped (ffmpeg loudness, no ffmpeg); the 4 window suites and the app passed. The two failures are the next two rows. This is the native MSVC result the server seat's log said was still owed. | done |
| 1 | Admission fixture after AGT-02 | `bc90e67dd` | `adi_plugin_admission_tests` failed on MSVC: "projects awaiting a durable identity ask no ledger". Cause: the base's AGT-02 Store now writes a project UUID when it creates a file, so the fixture's "legacy file with no UUID" had one. The fixture now clears it explicitly. Test-only. | Failing check seen in the slot run of `2df6b6502`; passes in both later runs. | done |
| 1 | `adi_agent_log_tests` on Windows | none | Failed on MSVC in the base itself (the control seat's code, not this chain's), in the full parallel run: "all three child writers append successfully", "competing processes lose no entries", "every appended entry has a distinct chronological position". It passed in the filtered run and in the second full run, so it is load-sensitive, not broken. Not mine to fix; listed under "For win". | slot runs of `2df6b6502` (fail), `703192574` and `1f017567` (pass) | reported |
| 1 | Hosting lease from the consent ledger | `703192574` | The server seat's first unbuilt row: "a host lease that the control owner can revoke during an active stream". New `src/juce/net_plugin_hosting.{hpp,cpp}` (in `adi_control`): `PluginHostingLeases`, the app's one owner. Its `authorizer()` is what `makePluginServerLoader` takes. It asks the AGT-03 ledger for the exact project file binding, connection, server endpoint and disclosure (audio bytes per block, events, parameters, state, each as an upper bound). A refusal becomes one pending `PluginHostingQuestion` for the window's prompt (`takeQuestions`, `answer`). This time: one load, the lease lasts for the device's life. One hour, one day, until revoked: the lease ends at the expiry, checked by the device's I/O worker (two atomic loads and the clock). `revoke(project, connection)` ends live streams and removes their ledger rows; `refresh()` re-reads the ledger, so a grant removed by another process ends its stream and a renewed one moves the expiry. Shared file touched: `src/adi/control/consent.{hpp,cpp}` (control seat) gains `ConsentLedger::standing()`, a read that consumes nothing; `CMakeLists.txt` one source and one test. | New `adi_plugin_hosting_tests` drives the real ledger file, the real loader and a counting server: refusal asks once and opens nothing; a block one second before the hour reaches the server, the block at the hour does not; a renewal mid-stream keeps it going; another process's revoke plus `refresh()` stops it; the owner's revoke stops it and empties the ledger; This time admits one load only and outlives 30 days; an audio-thread request gets nothing. On Windows the test fails rather than skip when the file has no durable binding (`1f017567`). | MSVC slot runs: filtered 11/11 at `703192574`; full core 302/303 at `1f017567` (the one failure is the next-but-one row). | done |
| 1 | Never a socket on the audio thread | `30bb6968c` | `PluginSocket::open/write/read` refuse on a callback thread (`audio::onAudioThread`) and count in `plugin_socket::callbackRefusals`; the refusal's error is short so it does not allocate. Before this the rule held by construction only, proved on Linux by a syscall trace that is not in the tree. | `adi_remote_tcp_playback_tests` now runs every live block under `audio::CallbackScope`, proves the guard refuses a probe, and asserts that the whole stall, recovery and disconnect run made no other TCP call from the callback. MSVC full core at `1f017567`: passes. | done |
| 1 | `adi_link_playback_tests` | none | Failed once in the full run at `1f017567` (62 s, five tempo-history checks of Link restart). It passed in the full run at `2df6b6502`; this chain touches nothing of Link or Warp between the two (only the hosting lease, the socket guard and their tests). Load-sensitive under twenty sessions on one PC. | slot runs of `2df6b6502` (pass), `1f017567` (fail) | reported |

**Chain head at the end of round 1: `1f017567`.** Last full check: MSVC Debug /WX core, 302 of 303 passed
(`adi_link_playback_tests` failed, unrelated, above); window suites last run at `2df6b6502`, 4/4.

| Round | Item | Chain head | What changed | How it was proved | State |
|---|---|---|---|---|---|
| 2 | Base moved to main | `2f12c0124` (merge below it) | `land/basics-1128c` is now an ancestor of `origin/main`, so BASE is `origin/main`; merged at `629a48341`, no conflicts. The local branch `held/server-chain` is checked out in round 1's worktree, so this round works on a local `r2/server-chain` and pushes to `origin/held/server-chain` (same for the log). | merge clean | done |
| 2 | The app's hosting owner, engine half (Next step 1) | `2f12c0124` | New `src/juce/net_plugin_pairing.{hpp,cpp}`: `PluginServerPairings`, the app-local pairing store: address + protocol (`adps-v1` or `audiogridder`) to connection id + server fingerprint, in `config/<app>/plugin-servers/pairings.json`, an owner-only file written through the AGT-03 private-file helpers (`control::detail::writeConsentFile`, its lock). Read at every lookup, so a pairing removed by another process is gone at once; an invalid file pairs nothing and is never overwritten; at most 64 records; an empty connection id is made (`pair-` + 32 hex). New `src/juce/net_plugin_owner.{hpp,cpp}`: `PluginServerHosting`, the one owner: `PluginHostingLeases(ConsentLedger(file))`, the pairing store, `PluginServerCatalogue(pluginServerCataloguePath(app))`, and `loader()` = `makePluginServerLoader(app, cataloguedPluginServerResolver(catalogue, pairings.lookup()), leases.authorizer())`; the loader shares the owner's state and may outlive it. `ui_main.cpp`: a `hosting_` member beside `loader_`; the three sites now call `loader_.fn(hosting_.loader())` (export render, project open, new project); `refreshPluginHosting()` from the 20 ms timer calls `refresh()` once a second (it touches no file while no remote device holds a lease). `play.cpp`: the player uses the same owner and records no grant (B is still open). CMake: both sources in `adi_control`; `adi_play` and `adi_play_render_tests` link `adi_control`. The `localVst3` argument stays empty: see Next step 4. | `adi_plugin_hosting_tests` gains `pairings()` (round trip, replace, second protocol, bad protocol/host/fingerprint refused, removal by another owner, audio thread refused, invalid file pairs nothing and survives a new pairing) and `owner()` against an in-process loopback listener that accepts and closes: unpaired, paired for the other protocol, paired with no cached list each refuse by name with no socket and no question; catalogued asks one question naming the paired connection, fingerprint, address and app; This time then connects to the paired port exactly once and the offline load fails by name with no local fallback; a live load with the grant spent falls back to the local loader; after another owner unpairs, nothing connects or asks. | slot 19, mode all: pending (below) | check pending |

| Round | Item | Chain head | What changed | How it was proved | State |
|---|---|---|---|---|---|
| 2 | Main merge and app-owner check | `0afb1ce3c` | Merged `origin/main` through #850. The app's offline export retains both the hosting loader and main's output transaction, cancellation lease and plug-in hold-off. | MSVC `/WX` application and UI suites passed on the original published round-2 head `2f12c0124`. The exact merged native head passed all 370 headless CTests and its player CTest after both configurations built under `/WX`. [Published round 2](https://github.com/arieladi/Adi/actions/runs/46277114550) · [Merged round 2](https://github.com/arieladi/Adi/actions/runs/46277561895) | Ready for landing. |
| 3 | Hosting authorization and refresh | `b60abe5ff2` | A single ledger transaction authorizes the load and determines its term. The owner publishes leases under the lock used by revoke and refresh. Unreadable ledgers end standing streams. The app uses a monotonic clock for its refresh interval. | Three assertions failed against the prior implementation. They pass with the fix, and an independently consumed This-time lease keeps streaming. Full strict Linux and native MSVC headless passed. | Ready for landing. |
| 3 | Real player loopback proof | `32ab100f46` | Added a named CTest for the unchanged player and a real CLAP module hosted in a second process. It uses an isolated test ledger and pairing store. | Linux Debug `-Werror` and native MSVC `/WX` player checks passed at the final chain head. Real render, 100 ms withheld reply, named disconnect, retained output and fallback measurements are below. | Ready for landing. |
| 3 | Hosting consent isolation | `0dd4a44645` | The ledger binds a hosting grant to the sending app and exact transport, address and fingerprint. Recipients with the same identifiers on a different app or transport need approval. Grants from the earlier held implementation need approval again. | Four assertions failed against the prior scope. The strict final hosting suite passed all 82 assertions, consent passed 75, and admission passed 27. Full strict Linux and native MSVC headless passed. | Ready for landing. |

The final `0dd4a44645` Linux GCC Debug build passed with `ADI_WERROR=ON`,
libstdc++ assertions, Pd and acceptance enabled. All **370 tests** selected
by `ctest -LE performance` passed in 347.34 seconds, with zero skips. The
six current validators and all four compiled SPEC layout checks passed.
The exact final source also built the headless targets, `adi_app`, `adi_play`
and its tests under native MSVC 19.52 `/WX`. All 370 native headless CTests
passed in 850.08 seconds. Both native player CTests passed, including the real
loopback gate in 7.55 seconds. [Final native check](https://github.com/arieladi/Adi/actions/runs/46278583916)

**Ready for landing** at `0dd4a44645` for the app hosting owner, consent and
loopback player items above. Win lands the held chain behind the basics.

## The gate, where it stands

1. The real `adi_play` opened a paired and catalogued native CLAP device through
   the app's hosting owner and the consent ledger. A test helper prepares only the
   private fixture profile. The player rendered 3,072 stereo frames at 48 kHz.
   Its PCM matched the local CLAP render bit for bit after the declared 64-frame
   link delay. The public grant flag remains the director's choice B.
2. `adi_play --dry --save-state` opened a project carrying the same remote
   device identity with the paired port unavailable. It loaded the exact
   installed CLAP descriptor and saved the real fixture's `0x02` chunk.
   DEV-25 still supplies the full VST3 class-ID lookup.
3. The live stall, recovery and disconnect fixture exercises the TCP worker
   under the callback socket guard. The test passes in the full Linux run.
4. The real player waited through a 100 ms withheld reply and published only
   after release. A separate mid-render disconnect named `Native host test` and
   `server #7` and left a pre-existing WAV byte-for-byte intact. The Session
   render and leading-silence regressions also pass in the full Linux run.

What needs two machines: a physical-link latency and jitter reading and PTP between two clocks
(ADR-0107 d5); a stock server across a real LAN with a real interface; mDNS discovery across a real
switch. Everything else above runs on one machine over loopback.

## Next, in order (for whoever continues)

1. ~~The app's hosting owner, engine half.~~ Built in round 2 (`PluginServerHosting`,
   `PluginServerPairings`, rows above). What a stock-server pairing's fingerprint proves still depends on
   question A; the store records what its owner gives it and decides nothing.
2. The real `adi_play --render` test is in the chain. Its private test helper
   seeds pairing, catalogue and This-time consent via the engine APIs. Public
   CLI options to pair a loopback server and grant This time still await B.
3. The window's half (consent prompt from `takeQuestions`/`answer`, the server list, Revoke in the
   Privacy list) needs pictures agreed first (ADR-0243): not to be built before the director's sheet.
4. DEV-25's full-class-ID lookup for the VST3 fallback and the trusted stock parameter map (call sites
   exist: `Vst3ClassLookup`, `PluginServerPairing::stockParameters`). Found in round 2: the local
   catalogue cannot answer it today. JUCE's `PluginDescription` keeps only a 32-bit hash of a VST3 class
   (`uniqueId`, used by `movedVst3` in `juce_device_loader.cpp`), and the scanner records no full
   16-byte class ID anywhere (`git grep -i "tuid\|fuid"` finds only the event-list COM code). So the
   lookup first needs the isolated scanner to read each class's full ID from the module's factory and the
   plug-in registry (`data/plugins.sqlite`) to keep it: a registry change for DEV-25's owner, not this
   stream. Until then `hosting_.loader()` is passed with an empty `localVst3`, so a stock (VST3) device
   with no server falls back by the project's saved JUCE identifier, which a server-authored row (full
   class ID) does not have: it becomes the named placeholder. A native (CLAP) device falls back by its
   descriptor ID, which works today.

## For the director

A. (Carried from the server seat, still open.) Which servers does the release talk to? (a) Only the
   ADI server, with an authenticated, encrypted connection; (b) that, plus the stock AudioGridder server
   as an option you switch on per server for a trusted home network. **Recommendation: (b)**, off by
   default, because the stock server is what exists today and it already matched local Surge XT bit for
   bit. Reply: "A b" or "A a".

B. May `adi_play` (the command-line player, not the app) record a This-time hosting grant from a flag you
   type, so a server can be tested without the window's prompt? **Recommendation: yes**, This time only,
   never a standing grant from the command line. Reply: "B yes" or "B no". Until answered, step 2 of
   "Next" is held and step 1 goes on.

## For win

- `adi_agent_log_tests` failed once on MSVC in the base (`land/basics-1128c`, from `control/agent-chain`):
  its three-process timeline check, in a full parallel run; it passed in two later runs. The control
  seat owns it.
- `adi_link_playback_tests` failed once in a full parallel run at `1f017567` and passed at `2df6b6502`.
- This chain changes the control seat's `src/adi/control/consent.{hpp,cpp}` by one added method
  (`ConsentLedger::standing`), and `src/juce/net_plugin_socket.hpp` (the server seat's).

## Reserve

(none yet)
