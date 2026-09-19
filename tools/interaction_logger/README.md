# interaction logger

Press a hotkey, a Ctrl+F-style bar appears, type what you are about to do, hit
Enter. Everything on screen and every click/keystroke is recorded until you press
the same hotkey again, and the session is saved in a folder named after your
description.

```
Ctrl+Shift+F9   ->  [ Record:  drag a sample onto track 3        ]  ->  Enter  ->  recording
Ctrl+Shift+F9   ->  saved to  ~/Documents/InteractionLogs/drag-a-sample-onto-track-3_20260919_1412/
```

Runs on Windows and macOS from the same files; sessions from both land in one
dataset. Output is a drop-in for
[AIComputerInteractionLogger](https://github.com/hemangjoshi37a/AIComputerInteractionLogger)'s
`src/dataset_exporter.py`, so its Claude computer-use / OSWorld / HuggingFace
exports work on these sessions (verified on both machines, see *Why not
upstream's recorder* below).

## Setup

```bash
install.cmd        # Windows
sh install.command # macOS
```

Creates `.venv` next to the scripts and installs `mss`, `Pillow`, `pynput`,
`psutil`, plus `pywin32` or the `pyobjc` frameworks depending on the machine.
Then check it works:

```bash
.venv\Scripts\python.exe selftest.py       .venv/bin/python selftest.py
.venv\Scripts\python.exe selftest_ui.py    .venv/bin/python selftest_ui.py
```

### macOS also needs three privacy grants

All under **System Settings > Privacy & Security**, and all for whatever app you
start the logger *from* — Terminal, iTerm, your editor — not for `python` itself.
macOS attributes permissions to the responsible process, so adding the venv's
python binary to those lists does nothing at all.

| grant | without it |
| --- | --- |
| Screen Recording | every frame is your wallpaper, and window titles are blank |
| Accessibility | the hotkey never fires |
| Input Monitoring | no clicks or keystrokes are recorded |

Every one of those fails **silently** — no error, just an empty session — so the
daemon and both selftests check first, name the ones that are missing and the app
to grant them to, and refuse to start. `--skip-permission-check` overrides that if
the check is ever wrong.

## Use

```bash
start_logger.cmd        # Windows
sh start_logger.command # macOS
```

Leave that terminal window open — **minimise it**, because capture is full screen
and an un-minimised window ends up in your frames. It prints a status line every
15s while recording, and the session summary when you stop.

| Windows | macOS | does |
| --- | --- | --- |
| `Ctrl+Shift+F9` | `Ctrl+Opt+Cmd+Up` | open the bar / stop the current recording |
| `Enter` | `Enter` | start recording with the typed description |
| `Esc` | `Esc` | close the bar without recording |
| `Ctrl+Shift+F10` | `Ctrl+Opt+Cmd+Down` | quit the daemon (stops and saves any live recording first) |

Nothing is captured until you press Enter. The bar hides itself and hands focus
back to the window you were in before the first frame is taken, so it never
appears in the recording.

To start it at login on Windows: `powershell -ExecutionPolicy Bypass -File
install_startup.ps1` (`-Remove` undoes it). It is not installed unless you run
that. There is deliberately no macOS equivalent — see *Where the two machines
differ*.

## What a session looks like

```
drag-a-sample-onto-track-3_20260919_1412/
├── events.csv        Timestamp,EventType,Data     <- upstream-compatible
├── screenshots/      screenshot_<epoch_ms>.png
├── session.json      description, target window, geometry, counts
└── label.txt         your description, verbatim
```

`events.csv` event types and `Data` formats, exactly as upstream writes them, and
identical on both machines:

| EventType | Data |
| --- | --- |
| `screenshot` | filename inside `screenshots/` |
| `mouse_move` | `x=960, y=540` |
| `mouse_click` | `x=960, y=540, button=Button.left, pressed=True` |
| `mouse_scroll` | `x=960, y=540, dx=0, dy=-2` |
| `key_press` / `key_release` | `key=Key.ctrl` or `key='s'` |
| `window_change` | JSON: `title`, `process_name`, `pid`, `bounds` |

### Coordinates

Recorded coordinates are **frame pixels**: they index straight into the saved
screenshots, no conversion needed. `session.json` carries the exact transform back
to raw screen coordinates:

```
screen_x = frame_x / coordinates.scale.x + coordinates.origin.x
```

Two different lies have to be corrected to make that true, one per platform, and
both end up in the same `scale`:

- **Windows** hands a non-DPI-aware process a virtualised desktop — a 1280x720
  screen while `pynput` reports real 3840x2160 mouse positions, so every recorded
  click lands 3x off. The daemon opts into per-monitor-v2 DPI awareness to stop
  that, then scales for the 1920-wide downscale.
- **macOS** never lies about the screen — `pynput`, Quartz and tkinter all speak
  logical points — but the *capture backend* may not return one pixel per point.
  On a Retina display `mss` can hand back the 2x backing store while the mouse is
  still reported in points.

Rather than ask an API which of those is happening, `recorder._capture_scale()`
grabs a 64px corner at start and compares what came back to what it asked for.
That is measured, not assumed, because the answer depends on the `mss` build as
much as on the display: `mss` 10 requests `kCGWindowImageNominalResolution`, so a
2x Retina Mac comes back at 1x today, and one line of its own config flips that.
Windows always measures 1.0, so nothing changes there.

## Disk

Full-screen capture is expensive. Measured on each machine, at 5 fps:

**Windows** (3840x2160 source, downscaled to 1920 wide):

| setting | per hour |
| --- | --- |
| native 4K PNG | ~12 GB |
| 1920-wide PNG (default) | ~5.1 GB |
| 1920-wide JPEG q88 | ~4.3 GB |
| 1920-wide WebP q85 | ~1.8 GB |
| 1920-wide PNG, mostly static screen | ~0.7 GB |

**macOS** (MacBook Air M1, 2560x1600 Retina panel scaled to 1440x900 points;
`mss` captures at point resolution, so frames are 1440x900 and `max_frame_width`
never kicks in):

| setting | per hour | encode |
| --- | --- | --- |
| PNG, every frame (default) | 4.7 GB | 23 ms |
| JPEG q88, every frame | 3.5 GB | 4 ms |
| WebP q85, every frame | 1.8 GB | 34 ms |
| PNG, mostly static screen | 1.0 GB | — |

Identical frames are not rewritten — the tick is still logged, pointing at the
last file — so a mostly-still DAW screen costs very little; the static row above
wrote 22 files for 100 ticks. For long sessions drop the frame rate first:
`start_logger.cmd --fps 2`. WebP is the only format that saves real space — JPEG
at a quality worth keeping barely beats PNG on UI screenshots — and it is the
slowest to encode on both machines, though still comfortably inside a 5 fps
budget. The Mac's frames are a quarter of the pixels of the Windows machine's
source, which is most of why its PNG row is cheaper.

## Options

Edit `config.json`, or pass flags (flags win):

| setting / flag | default | notes |
| --- | --- | --- |
| `hotkey`, `quit_hotkey` | `<ctrl>+<shift>+<f9>`, `<ctrl>+<shift>+<f10>` | pynput syntax; see `"darwin"` below |
| `screenshot_freq` / `--fps` | 5 | frames per second |
| `max_frame_width` / `--max-frame-width` | 1920 | `0` = native resolution |
| `screenshot_format` / `--format` | `png` | `jpeg`/`webp` are smaller; see note |
| `capture_mouse_moves` / `--no-mouse-moves` | on | off = clicks and scrolls only |
| `dedupe_screenshots` / `--no-dedupe` | on | skip rewriting unchanged frames |
| `motion_threshold` | 0.001 | fraction of the frame that must change to count |
| `mask_text_keys` / `--mask-text` | off | log typed characters as `'*'` |
| `base_output_dir` / `--base-dir` | `~/Documents/InteractionLogs` | |
| `--skip-permission-check` | off | macOS only; start anyway |

One config file serves both machines. A section named after `sys.platform`
overrides the shared settings on that machine only, and is ignored everywhere
else:

```json
"darwin": {
  "hotkey": "<ctrl>+<alt>+<cmd>+<up>",
  "quit_hotkey": "<ctrl>+<alt>+<cmd>+<down>"
}
```

**Why arrows on macOS.** The hotkey is deliberately not suppressed, so it also
reaches whatever you are in — it has to be something a DAW will shrug at. That
rules out most of the keyboard twice over. `F9`..`F12` are media keys unless you
have turned that off in System Settings, so `pynput` never sees them. And a
*letter* is worse: `pynput` canonicalises any key that produces a character by
that character, so `<cmd>+l` stops matching the moment a non-latin keyboard layout
is active — on this machine, with Hebrew installed, it silently never fires.
Arrows produce no character and no media event, so they are matched by virtual key
code and survive the layout. `selftest.py` checks whichever hotkey you configure
for exactly this.

With `jpeg`/`webp` the session also gets one `frame_reference.png`, because
upstream's exporter sniffs resolution from the first `.png` it finds.

## Worth knowing

- **This logs every keystroke system-wide while recording**, not just in the
  target window — passwords included if you type one. `--mask-text` replaces
  typed characters with `*`; the safer habit is to stop the recording first.
- The stop hotkey itself lands at the end of the log (`Key.ctrl`, `Key.shift`,
  `Key.f9`; `Key.cmd`, `Key.alt`, `Key.up` on macOS). Trim the last few key
  events if they matter.
- **The mouse cursor is not in the frames** on either machine — neither Windows
  screen capture nor `CGWindowListCreateImage` includes it. The coordinates are in
  `events.csv`; draw it in if you need it visible.
- Capture is full screen, and the `window_change` log tells you which window was
  focused at any moment. Cropping to one window is a post-process using
  `session.json`'s `target_window` bounds.
- The bar renders Hebrew in logical order without bidi shaping, so an RTL
  description looks reversed while you type it. The saved folder name is correct.
- One recording at a time. A second hotkey press always means "stop".
- If nothing ordinary is on screen — every window hidden, just the macOS Desktop —
  there is no window to latch, `target_window` is `null` and focus is not handed
  back anywhere. Windows behaves the same way when there is no foreground window.

## Where the two machines differ

Everything above is identical on both. These are the places macOS genuinely
forced a different answer rather than a different spelling:

- **One keyboard tap, not two.** A tkinter process that holds two `pynput`
  keyboard listeners at once is killed outright by macOS — HIToolbox aborts with
  *"Text Input Sources or Text Services Manager API is being called in two threads
  concurrently"* — and a hotkey listener plus a running recorder is exactly two.
  So on macOS the daemon's one listener feeds both (`logger_daemon.HotkeyListener`
  implements the recorder's key-source protocol) and the recorder opens none of
  its own. Windows has no such rule and keeps the two independent listeners it was
  shipped with; the gate is `logger_daemon.SHARE_KEYBOARD_TAP`.
- **Focus goes back to an application, not a window.** macOS has no
  `SetForegroundWindow`; `focus_window()` looks up the owner of the latched
  CGWindowID and activates *that app*, which restores its own key window. Since the
  bar only ever latches the frontmost window, that is the same window in practice.
  The permission structure is the same as Windows': it only works while we are
  still the active app, which is exactly when the bar calls it, so no synthetic
  keystroke is injected into the recording on either machine.
- **The bar has to claim the app first.** A tkinter window opened from a
  non-active macOS application is drawn but never becomes key, and every keystroke
  keeps going to the DAW. `osutil.activate_self()` is a no-op on Windows.
- **No login item.** `install_startup.ps1` has no macOS twin on purpose: a
  LaunchAgent is a different responsible process, so it would need its own copy of
  all three privacy grants, and you would get a daemon that looks like it is
  running and records nothing. Start it from a terminal.
- **`process_name` is an application name**, `Ableton Live 12 Suite` rather than
  `Live.exe` — Quartz's `kCGWindowOwnerName`, the closest analogue there is.

## Why not upstream's recorder

The repo's capture path does not run, so only its *exporters* are reused here.
Checked against commit `a4bddcb`, 2026-09-19:

- `src/recorder.py:66` calls `AudioRecorder(self.audio_file)` but
  `src/audio_recorder.py:7` requires `(audio_file, config)`. Every
  `start_recording()` raises immediately, and the surrounding `try/except`
  swallows it into a log file — you get an empty session directory.
- `DatasetRecorder(base_output_dir=…, screenshot_freq=…, audio_channels=0)`
  matches no constructor in the repo. `audio_channels: 0` would also raise
  `wave.Error: bad # of channels`.
- `requirements.txt` pins `PyYAML==5.4.1` and `numpy==1.26.2`, neither of which
  installs on Python 3.14 (PyYAML fails to build: `'build_ext' object has no
  attribute 'cython_sources'`).
- `start_recording(duration)` is a blocking `time.sleep`. There is no stop hook,
  so hotkey start/stop cannot be built on it.
- Screenshots are written as `screenshot_{int(timestamp)}.png` — whole seconds,
  so anything above 1 fps overwrites its own frames.

What upstream is genuinely good for is `src/dataset_exporter.py`. Point it at a
session from here:

```python
from src.dataset_exporter import DatasetExporter
DatasetExporter().export_to_claude_computer_use(session_dir, out_dir)
```

That was run end-to-end against a session from this tool on **both** machines. On
Windows: events parsed, resolution sniffed as 1920x1080, clicks emitted as
`{"action": "left_click", "coordinate": [600, 450]}`. On macOS, against a session
clicked dead centre of a 1440x900 frame: 20 events parsed, resolution sniffed as
1440x900, and

```json
{"action": "left_click", "coordinate": [720, 450]}
```

`export_to_osworld` and `export_to_huggingface_vlm` also run on a macOS session;
the HuggingFace one normalises the same click to `[0.5, 0.5]`, which is an
independent check that the transform is right. Two upstream quirks: it stuffs the
whole `window_change` JSON blob into `window_title`, and `export_to_osworld`
hardcodes `"environment": "Windows"` whatever the session is.

## Files

| file | |
| --- | --- |
| `logger_daemon.py` | hotkey listener, state machine, entry point |
| `overlay.py` | the command bar |
| `recorder.py` | capture engine and session writer |
| `osutil.py` | picks the platform backend; import this, not the two below |
| `winutil.py` | Windows: DPI awareness, window facts, focus restore |
| `macutil.py` | macOS: the same, plus the privacy-grant check |
| `selftest.py` | headless capture + output-format checks |
| `selftest_ui.py` | scripted bar → record → stop → saved run |
