# Real-window script seat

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
- Reservations for WTS-05. Op name, application command ID and schema minor are unused.
  UiControl's `ui.*` names and component IDs are local to the window.

## For the director

- DF-W50 is still open after checking DECISIONS.md. In Live 12, what is the spacing of the
  Note Editor's Medium adaptive grid with a one-bar clip filling about 1,600 pixels? The
  Windows 10 walk reported ADI's quarter-note floor in that test.
