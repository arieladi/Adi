# Real-window script seat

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
