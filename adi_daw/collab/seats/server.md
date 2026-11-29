Continued in [held/server-log](https://github.com/arieladi/Adi/blob/held/server-log/adi_daw/collab/held/server.md).

## Still unbuilt

- Production app activation needs the AGT-02/03 changes to land, a host
  lease that the control owner can revoke during an active stream, and the
  DEV-25 full-class-ID and stock parameter maps. The project writer and local
  consent ledger are on `control/agent-chain` at `d68937dc5`. The window and
  authenticated production fork have separate rows.
- Physical two-host PTP evidence needs separately clocked endpoints and PHC
  access. This runner supplies isolated network namespaces on one kernel.

On 28 November the server chain merged PR #830, both checker branches, and
current `origin/main` at `c0d22ae45`. See the latest verification below.

I took the server engine seat on 27 November 2026.

| Item | What changed | Proof | State |
| --- | --- | --- | --- |
| DF-E92 wire study | Read the pinned stock v13 client, server and JUCE wire layouts. Recommend an ADI-native client, with a negotiated extension in the server fork for full plug-in identity and CLAP events. Stock TCP has neither peer authentication nor encryption. | Checked 40 source and local links and compared the release and master audio/handshake layouts. All five validators pass. Chain `700450592`. | Study complete. Live stock-server interoperability remains a separate proof. |
| DF-E92 latency probe | Added a standalone UDP echo probe with monotonic RTT, synchronized one-way samples, loss, jitter and block deadline reporting. | Four regression tests passed on Python 3.12 and 3.13 with warnings as errors. At 48 kHz / 64 frames, 1,000 512-byte loopback exchanges had 37.787 µs median RTT, 104.579 µs p99, zero loss and one 1.333 ms deadline miss in the unsynchronized repeat. Same-host system and TAI clocks exercised the directional mode. Chain `49fd0e230`. | Probe complete. Awaiting a second physical host and synchronized clocks for a PTP reading. |
| DEV-27 client engine | Added a native v13 transport and a one-quantum `DeviceInstance` pipeline. A project-scoped owner supplies the authorized connection. Live playback tries the local plug-in when opening the server fails. Isolated WAV, freeze and player renders wait for replies and fail by device name. Shared edits in CMake, Session, the loader and render entry points wire the seam. | 24 device checks, zero realtime allocations, one withheld-block miss, dry branch preserved. Nine TCP fixture scenarios. The actual CLAP loopback export matched 1,732 local samples exactly and discarded staged audio on disconnect. The official Linux 1.2.0 server played ADI Test Plain through Session with 64 samples of declared latency and all 64,000 compensated samples bit-identical to a local VST3 host. The stock trial used a scratch-only scheduler fallback after the container refused realtime priority. The strict GCC Debug build passed all 284 CTests (including acceptance), the five validators and the SPEC ABI layout check. Both changed JUCE player sources compiled with warnings as errors, and the Linux VST3 fixture linked. Chain `54152f6f4`. | Engine proof complete. Release consent ledger wiring, state round trip, CLAP server fork and two-machine/PTP evidence remain open. |
| DF-E92 isolated link measurement | Repeated the probe across two isolated network namespaces joined by veth, counting deadlines at 48 kHz / 64 frames. | 1,000 unsynchronized echoes had RTT 24.697 µs median and 104.578 µs p99, zero loss and one budget miss. Shared system and TAI runs measured directional latency and jitter. Chain `9ada11734`. | Distinct network endpoints proved. The VM has one kernel clock and no PHC device for a physical two-clock PTP run. |
| DEV-27 live server loss | Drove the real graph and TCP worker against a peer that withholds a reply, resumes and closes. Added a barrier-driven CTest for dry-track isolation, exact sequence, counted misses, resumption and a named disconnect. | Three isolated-link runs had 152 misses each, all 152 corresponding blocks preserved the dry path exactly, and callback allocation count was zero. The portable regression passed 49 runs and failed a build that replayed stale replies. A trace recorded 0 callback and 66 worker network syscalls. Chain `b852c08f2`. | Live disconnect acceptance passes. |
| DEV-27 typed CLAP block codec | Added bounded typed CLAP events to the native block format. It carries port, channel, key, note ID and double-precision values with packet-relative offsets and input order. It distinguishes plain and normalized parameters. | Same-key notes with separate IDs and fractional tuning matched by bits. The regression checked 16 events, golden bytes, boundaries and 1,088 truncated inputs. Strict CTest and ASan/UBSan passed. Chain `d8085048c`. | Codec complete. Continuing with TCP activation and plug-in playback. |
| DF-E92 state capture and recall | Serialized bounded state requests on the device worker. Save names an unresponsive device, retains its last blob, then captures the others. Covers state already stale when the device first attaches. | Device suite 30 checks, ParamOps 207. Withheld state capture returned in 500.568 ms. Official stock ADI Test Plain read back a changed 193-byte blob exactly and played after recall. Mutants for an indefinite wait and loss of stale-save handling both failed. Chain `c3e3b833f`, `937a16c47`. | Engine save receipt complete. The first-block stock Surge fault was isolated and repaired in the continuation below. |
| DEV-27 native CLAP transport and Surge XT | Added versioned loopback TCP for typed CLAP blocks, activation and state. Played actual Surge XT 1.3.4 through the native CLAP server fixture and the official stock VST3 server. | Both 48 kHz / 64-frame host comparisons matched all 64,000 compensated samples exactly. The native Session preserved distinct same-key note IDs and exact +0.125/−0.375 semitone settings. The stock run matched the local `adi_play` WAV using retrigger controls and a scratch scheduler fallback. The native transport fixture passed strict and sanitized runs. Chain `08c57e73b`. | Surge matching and expression acceptance pass. Stock state readback was exact but Surge went silent after the set. |
| DEV-27 project admission | Session reads the current project request and asks the app for the exact paired endpoint and AGT-03 hosting lease. The worker checks that lease before connection, audio or state. Discovery defaults off. | Tests cover remap, another project, absent project UUID, revocation during a render, audio-thread refusal, stock token rejection and offline success through a granted TCP peer. Chain `4e220c13d`. | Engine admission is built. The durable ledger and UUID writer are the AGT-03 and AGT-02 owners’ rows. |
| DEV-27 stock catalogue wire | Added bounded v13 catalogue enumeration without activating any plug-in. Returns separate lookup tokens for the cache bridge. | 13 strict and sanitized fixture cases included malformed data and duplicate tokens. Official unmodified Linux server returned four VST3 entries without the scheduler fallback. Chain `6f19bac95`. | Stock metadata wire complete. |
| DEV-27 discovery and cache | Added opt-in mDNS, a bounded stock catalogue query into the app-local cache, and exact paired routing by full class or descriptor ID. Live VST3 fallback accepts the approved local class mapping and retains the stable ID. | Disabled browse emits no UDP. The official 1.2.0 server was discovered over isolated multicast in 753.233 ms. The granted catalogue probe took 18.5103 ms, returned four stock entries and cached the independently mapped full class ID. Tests cover cache read without peer contact, denied query, remap, unmapped/ambiguous rows and stable route matching. Chain `385432418`. | Engine discovery, cached rows and local resolution seam built. |
| DEV-27 fallback and separate-endpoint Surge | Opened the placeholder path with both the server and installed plug-in unavailable. Repeated the stock Surge render across two veth namespaces and verified native Surge recall in a fresh host. | The placeholder test asserts name, UID and preserved state bytes. Both stock runs matched the local PCM exactly across 64,000 compensated samples, with 64 samples of declared delay. Their 1.333 ms budget misses were 30 and 37 of 501 audio exchanges. Native CLAP recalled 50,208 bytes exactly and reproduced all 64,000 PCM samples. Chain `b15143a46`. | Stock playback and native state pass. The subsequent warm-up item covers the first-block recall fault. |
| DEV-27 Windows readiness | The checker lists no server row or branch. Replaced over-aligned cursor layout with explicit cache spacing and fixed the signed-width Winsock control constant. Added Unicode cache and oversized datagram regressions. | Strict MinGW x64 builds and Wine passed remote device (40 checks, zero callback allocations), stock and native TCP, CLAP codec and Windows UDP discovery. The checker’s native MSVC result is still owed. Chain `61d65456e`, `39d9d4168`, `d392ec815`. | Cross-target Windows regressions pass. |
| DEV-27 checked-in native host proof | Added a test-only real CLAP host in a second process over TCP. Drives same-key per-note tuning, offline render mode, state and delay. | 256 exact samples with 71 reported samples (64 link + 7 plug-in). 24 parallel repeats passed. A scratch mutant routing both expressions to one ID failed. Chain `2c6dad892`. | Repeatable host regression complete. |
| DF-E92 stock state first block | Kept the original control deadline and exchanged one silent, event-free block after state acceptance, before musical input. | Official 1.2.0 with Surge XT 1.3.4 loaded a 67,061-byte authored state in ADI Session and matched all 64,000 compensated samples from local player. First note peak 0.253958732. Removing only the warm-up reproduced 64,000 zero samples. Chain `aceab8860`, `033840c88`. | Tested stock recall fault fixed. |
| DEV-27 remote control engine | Published stable remote parameter slots and acknowledged values, retained user values across connection rebuilds, refreshed state through bounded worker controls, and gated controls on the hosting lease. | 40 strict checks, zero callback allocations. Mutations caught missing replay and fabricated acknowledgements. Chain `a7f5109ec`. | Device control seam complete. |
| DEV-27 native control and automation | Added opt-in native parameter manifests and set/readback, plus actual CLAP parameter testing. | The host applied the normalized gain event at frame 40; the real effect changed both voices at sample 47 with its declared DSP delay. Remote PCM matched all 256 aligned samples. An off-by-one mutant failed. Chain `79309a2ce`. | Native manual and sample-accurate controls proved. |
| DEV-27 stock manual parameters | Added explicit trusted stock-index to project-ID mappings, bounded normalized control readback and separate manual-only presentation capability. | 19 stock fixture scenarios pass on Linux and Windows PE under Wine. Official stock VST3 Drive acknowledged 0.625. The fixture rejects ambiguous indices and verifies no send after grant revocation in the engine seam. Chain `33e8237fe`. | Scoped stock manual control complete. |
| DEV-27 stored controls on Session open | Tested stock controls through `Session::load` and its normal `plugin_params` restore. | The authorized device and server both observe the stored 0.625. The strict full run passed all 291 tests. Chain `76e8b92c5`. | Session restore proved. |
| DEV-27 native manifest validation | Made narrow wire integers shift in unsigned arithmetic under instrumentation. | Strict ASan and UBSan rejected all 118 truncated prefixes, duplicate selector, overlong field and nonfinite feedback. Windows native TCP passed after the fix. Chain `b1359ca50`. | Wire bytes and rejection behavior verified. |
| DF-E92 main merge and SC-430 | Merged `origin/main` at `6e684bda4`. Shared ParamOps now uses main's best-effort stale-state receipt and keeps the remote worker's diagnostic for strict captures. | The focused regression checks the strict diagnostic, preservation during a best-effort save and retention after reopening. Chain `8fa1ac1e7`. | Merged and checked. |
| DEV-27 export preflight | Reused the named remote-device check before staging, including signed-delay ranges that render no graph block. | Baseline wrote 32 frames with the server unavailable. The fixed run named the device and server, wrote zero frames and produced no WAV. The same local placeholder still exported 32 silent frames. A granted server matched all 1,732 local samples. Chain `03ad65157`. | Leading-silence and ordinary remote export checked. |
| DF-E92 stale state from an absent server | Added unresolved remote devices to the shared Save/Quit stale receipt and kept acknowledgement from requesting the captured bytes twice. | Both assertions failed against the merged baseline. Strict ParamOps now passes all 232 checks. Local placeholder saves keep their existing behavior, stored remote bytes survive and the other device's changed state still saves. Chain `3da2e9178`. | Save/Quit engine receipt checked. |
| DEV-27 project-file consent binding | The server loader supplies its open Store synchronously at lease issuance. The control ledger can derive its separate native file binding even when two files share a UUID. | Strict standalone admission passed 22 checks in 209 ms. The test saves and opens a real native copy, verifies the common UUID and declines the copy before the processor is made. A scratch mutation that forwarded the first file instead of the requested file failed that assertion. Windows x64 Werror compiled the updated admission and Session test inputs. Chain `548025a7a`. | Engine issuance seam complete. Runtime lease publication and production wiring remain with the control and app owners. |
| DF-E92 / DEV-27 main and checker merges | Merged the tenth basics bundle and subsequent main changes. The Windows branch avoids a compiler shadowing diagnostic and parses integer inputs through pointers. The libc++ branch passes unsigned byte views to the pinned JSON library. | Chain `dd26236dd` includes `321ea3fb2` and `5cce04174`. Full merged Linux headless passed. | Pushed. |
| DEV-27 shared copies | Admission refuses a disabled project server before pairing or requesting consent. The fixture covers a default share and an explicit preserved copy with the original UUID. | Both disabled-row assertions failed against the merged baseline. Admission passed all 27 checks after the fix. Chain `6d313f591`. | Verified in the full headless run. |
| DEV-27 merged automation behavior | A saved Activator waits for a missing plug-in, and an authored parameter lane yields while the loaded device declares that parameter manual-only. The Session and parameter binding changes run before graph publication. | The baseline blocked the missing-local-effect WAV and sent a manual-only event that caused the remote render to fail. The fixed VST3 fixture kept all three lanes and delivered only the automatable lane. Render queue passed 466 checks. Chain `dd1f3bac6`. | Verified in the full headless run. |

## For the director

A. Stock server support in the release. I recommend using stock TCP for the trusted-LAN interoperability trial and requiring an authenticated, encrypted connection to the ADI server for the release. Decide whether the release also exposes stock TCP as an explicitly selected trusted-LAN option.

## DEV-27 acceptance

- Typed CLAP expression passes through TCP and two ADI Sessions using the official Surge XT CLAP. The paired notes retain their independent IDs, frame offsets and exact tuning.
- Link latency is measured on loopback and between isolated veth endpoints. Request-driven processing keeps its declared 64-sample quantum. The loaded veth trial misses some realtime periods in this runner. A physical two-clock PTP run needs separate hardware and a measured clock-offset bound.
- Surge XT matches the local render exactly on the stock VST3 and native CLAP paths after the declared quantum. Losing the TCP server counts missed blocks and leaves another track’s aligned samples exact.
- The engine has scoped connection admission, opt-in discovery, app-local cached metadata, an exact-identity route, local fallback and a named placeholder retaining state. Offline export stops without publishing a WAV when the server fails. The state receipt preserves stored data and names stale devices for the save owner.

## For win

- AGT-02’s durable UUID writer and AGT-03’s ledger are the sources for the app owner’s hosting lease and revocation. The seat exposes the gate and its tests. A project UUID is required before a ledger check.
- The ledger’s current `authorize` consumes a one-time grant and reads the ledger file. The I/O worker needs a local lease publication with expiry and revocation. The app adapter also needs the control owner’s encoding for the exact endpoint and paired peer and the disclosure scope for events and transport.
- DEV-25 / DF-E25(c) supplies the validated installed full-class-ID lookup to the VST3 loader and the trusted class map for stock catalogue tokens. The seat supplies both call sites. Browser presentation, the Privacy list and Save/Quit presentation belong to their separately owned rows.
- The release server fork owns authenticated transport and the VST3/CLAP production host. The native proof uses a loopback engine fixture. The stock worker now settles accepted recall before musical input, and native CLAP recall passes byte-for-byte.

## Verification

The strict GCC Debug build passed 290 of 290 headless CTests, including both
acceptance cases and the performance suite. The latest missing-server and
missing-local placeholder test rebuilt and passed in 0.27 s. All five
validators and the SPEC ABI layout check passed. The current JUCE render
suite compiled with warnings as errors and passed under private Xvfb,
including full-class-ID local fallback and mono, four- and six-channel
offline capture. Its existing JUCE MessageListener debug assertions during
settings discovery were nonfatal. Verified chain `f42f89a44`.

The strict GCC Debug continuation at `76e8b92c5` passed all 291 CTests in
254.92 seconds. Windows PE under MinGW and Wine exercised the actual CLAP DLL
over TCP with 256 exact compensated samples, and Windows UDP discovery and
the SQLite catalogue in a Unicode path with one deduplicated mapped identity.
The merged ParamOps, Session and both regressions also compiled as Windows
x64 objects with warnings as errors. The second merge from main was the
reservation update at `ed3da057c` in chain `7dfc9c8a7`.

The strict merged Linux build passed all 292 CTests in 252.41 seconds,
including both acceptance suites and the performance suite. The five
validators and SPEC ABI layout check passed. The file-binding change at
`548025a7a` then passed both targeted CTests with the rebuilt archive. The
fresh JUCE render suite passed with the same four nonfatal JUCE Debug
assertions seen in the earlier passing run.

On 28 November the strict GCC Debug build at `dd1f3bac6` passed all
293 tests selected by `ctest -LE performance` in 187.64 seconds. The SPEC
ABI layout and all six validators passed. Chain `bc7877193` adds main's
documentation-only PR #836 to the same code and test inputs.

The checker runs cover their supplied branches. Windows `321ea3fb2` built
both configurations with MSVC. It passed 289 of 291 suites in parallel,
and UI document and Warp playback passed on isolated reruns. Clang 20 and
libc++ at `5cce04174` passed all 290 headless and three offscreen JUCE
suites. [Windows checker](https://github.com/arieladi/Adi/blob/basics/wincheck-log/adi_daw/collab/basics/wincheck.md) · [libc++ checker](https://github.com/arieladi/Adi/blob/basics/libcxx-log/adi_daw/collab/basics/libcxx.md)
