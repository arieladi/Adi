# HI-07 — Hosted plug-in window Undo

## Still unbuilt

- None for HI-07.

## Scope

The opening image is captured before creating the hosted editor. A private edit lands as one step on
close or immediately before project Undo. The host still records exposed gestures separately. The
window keeps its own Undo shortcut. Save retains the current state and the original opening image.
Device Copy takes a detached image. The existing one-step Hot-Swap proof was kept byte for byte and
the document suite adds an in-place Hot-Swap case with the editor open.

## Verification

- Linux headless build with `ADI_WERROR=ON` and `ADI_ACCEPTANCE=ON`. `ctest -LE performance`
  passed all 369 tests.
- Linux JUCE passed 25 focused checks and all 250 checks against the bundled stateful VST3, plus the
  complete UI shell and plug-in editor suites under Xvfb. The keyboard regression exercises the
  hosted window's fallback routing with a test editor.
- Windows compiled the full native app and fixture targets with MSVC `/WX` from `3ba4912ba`.
  The window, document, plug-in editor and bundled VST3 suites passed. [Windows verification run](https://github.com/arieladi/Adi/actions/runs/46279316005)

| Date | Result |
|---|---|
| 2026-11-29 | Claimed HI-07 on `engine/plugin-window-undo` from `17faaa0ea`. Read the Undo review and `hotSwapLiveState` before starting the fixture tests. |
| 2026-11-29 | Finished HI-07 at `3ba4912ba`. Reproduced the failures before fixing them with the headless document harness and the real VST3. Verified the complete headless set, Linux JUCE, and native MSVC. Private state also reaches pinned exports without changing the live project history. |
