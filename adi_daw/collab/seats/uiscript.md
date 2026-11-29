# Real-window script seat

## 29 November 2026 — Main sync and offline export

Merged `ad3fcbebd` into the chain and kept the existing export probes and script launcher
on their separate startup paths. The new offline export check caught the reopened
OneShot track monitoring MIDI. The walk now clicks Monitor Off and checks the undo label
before opening Export. With Pd enabled and DISPLAY unset, AT-13 and the full nine-step
walk passed. The walk produced 11 PNGs and a 576,000-frame stereo WAV at 48 kHz.
Removing the Monitor Off gesture failed the expectation and exited 1.

On the first window run, all 29 Linux tests passed. The Windows MSVC `/WX` build and both
new UI fixtures passed. The broader Windows shell suite stopped at the existing SC-313
plug-in topmost fixture. This sync incorporates Win’s deterministic replacement. It also
includes the Clang portability correction below. [First window run](https://github.com/arieladi/Adi/actions/runs/46281475720)

**PR requested** — the landing head `a0c5dc28bd187a488d1216ec07573694773b6634` on
`seats/uiscript-chain`.

## 29 November 2026 — Clang build correction

The macOS window job on `303e8b669` rejected the look-and-feel getter as a `typeid` operand
under warnings as errors. UiControl now names the look-and-feel reference before taking its
dynamic type. All nine changed or new application and control translation units passed
Clang 19 syntax checks with warnings as errors and shadow checks. The Linux WTS-05 fixture
and AT-13 also passed. [First window run](https://github.com/arieladi/Adi/actions/runs/46281475720)

**PR requested** — the portability correction at `43c5175805b2974d85cdc4148e7bf8e7ff477cc2`
on `seats/uiscript-chain`.

## 29 November 2026 — One usable session

Added `adi_daw/tests/ui_scripts/one-usable-session.jsonl`, with an expectation at each of the
nine steps in ADR-0248 d2. It uses the application’s default new project, records through a
software audio callback, loads OneShot through Instruments, plays its computer MIDI keys,
edits notes and arrangement clips, hears a fader change while held, adds a return and group,
draws and hears a volume ramp, saves and reopens the same song, and exports Main.

Linux headless proof used the Pd-enabled application and warnings-as-errors objects. It exited
0, produced 11 PNGs and a transcript, and exported six bars of stereo WAV at 48 kHz
(576,000 frames). The fader had already changed the rendered level while the undo head still
held its prior value. Removing the C4 resize gesture failed the duration expectation and exited
1. A separate `--project` run opened the copy and preserved the source file’s SHA-256. A run
that quits before a terminal transcript record also exits 1.

The Arrangement sheet draws Spectrogram and Spectrum selectors above the Info View analyser.
The scripted 07-automation capture shows the spectrogram without a visible selector. The four
modes are reached by right-click in the current window. The Windows 10 walk’s DF-W50 reading
is still open. The seat left the design to the window lane.

To repeat the walk, build `adi_ui_script` with JUCE and Pd, then run
`adi_ui_script --new adi_daw/tests/ui_scripts/one-usable-session.jsonl --out <empty-folder>`.
The output includes the isolated ADI_HOME and the saved song.

**PR requested** — the nine-step walk at `303e8b669f92a03d8971ed214b90ff8340d07db9` on
`seats/uiscript-chain`.

## 29 November 2026 — CTL-09

Finished the app host’s Clients page. The listener stays off by default. The page shows the
loopback address and masked pairing token, offers the existing show or owner-only discovery-file
setting, lists the grants and recent refusals, and has Revoke, Disconnect and Rotate. A read
disclosure names the connected client and the kinds and sizes of data it asked for. Approval is
required before it reads the project. Revoke also removes existing disclosures for the client.
The pairing code uses the existing session bearer.

Proved over real loopback that `system.describe` answers with a generic project label, reads need
consent, a queued request and the very next request see Revoke, and restoring a grant requires
fresh consent. Disconnect leaves a second socket intact. Rotation retires the old token and
replaces the owner-only discovery file. Removing the actual revocation made the targeted check
fail. A separate headless two-window fixture shows both AdiWindow frames see an API edit.

**PR requested** — CTL-09 at `a1c811e7fddd8ff2d1aac05d544e5b0e1b2420fa` on
`seats/uiscript-chain`.

## 29 November 2026 — WTS-06

Built `adi_ui_script` over the application’s AdiWindow and fake peer. It creates an ADI_HOME per
run under its output, uses a software audio callback, and snapshots an input project into the
output before opening it. JSONL requests, named replies, frame steps, PNGs and expectations are
written to the transcript. The runner feeds scripted choices at the file chooser boundary.

Proved AT-13 on Linux with DISPLAY unset and GCC warnings as errors. The positive script uses the
peer to click Play and writes a PNG. The planted expectation on a stopped project exits 1 and
records the failure. The existing three-leg window workflow builds the runner through
`adi_ui_shell_tests` and CTest includes AT-13 as a fixture. Windows and macOS execution still
needs the workflow legs.

**PR requested** — WTS-06 at `2dd2596e450aaf27e25e7f5dcd9981e84db0b2d9` on
`seats/uiscript-chain`.

## 29 November 2026 — WTS-05

Built the in-process UiControl description and request path, stable Play and Arrangement IDs,
the shared software peer with dirty rectangles, and software captures. Input travels through
JUCE's peer. The reply follows the input and a frame, including JUCE's posted file drop.
Adapted the Melatonin Inspector component description under its MIT notice.

Proved AT-9 through AT-12 with the real AdiWindow under an isolated ADI_HOME and with DISPLAY
unset. The fixture checks Play after resize, Play click and Space, the drop and drag transaction
labels, one Undo per gesture, and rendering a screenshot. Linux GCC 14 ran with warnings as errors.
The missing Space alias was observed failing the dispatch test and the restored input passed.
JUCE Debug still emits X11 cursor assertions while dispatching through the software peer with no X
handle. The assertions do not change the dispatch results.

**PR requested** — WTS-05 at `2b65cb61233515da94ee498ef552013e84900588` on
`seats/uiscript-chain`. Win lands the chain.

## For win

- Claimed the WTS-05, WTS-06 and CTL-09 slice assigned by ADR-0257 d11.
- Reservations for this chain. No new Store op, application command ID or schema minor is
  needed. UiControl's `ui.*` names and component IDs are local to the window.
- The existing three-leg window workflow includes the AT-13 runner test. For the full walk on
  those legs, enable Pd in the workflow’s configure step. The Pd-enabled shell suite already
  includes `adi_ui_script_session_tests` through its CTest fixture. The current landing head
  still needs its Windows and macOS workflow results.
- CTL-09 uses the existing control setting keys and changes the listener only for one-client
  disconnect. The catalogue’s paired-surface visual streams still have their own backlog row.

## For the director

- DF-W50 is still open after checking DECISIONS.md. In Live 12, what is the spacing of the
  Note Editor's Medium adaptive grid with a one-bar clip filling about 1,600 pixels? The
  Windows 10 walk reported ADI's quarter-note floor in that test.
