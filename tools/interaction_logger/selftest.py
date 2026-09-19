"""Headless check that capture, writing and the output format all work.

Records a short session without the hotkey or the bar, injects a couple of
synthetic input events, then verifies the session on disk parses the way
AIComputerInteractionLogger's exporter expects.

    .venv\\Scripts\\python.exe selftest.py      (Windows)
    .venv/bin/python selftest.py                (macOS)
"""
from __future__ import annotations

import csv
import json
import re
import shutil
import sys
import tempfile
import time
from pathlib import Path

from PIL import Image
from pynput import keyboard

import osutil
import recorder as recorder_module
from logger_daemon import load_settings
from recorder import RecorderConfig, SessionRecorder, slugify

DURATION = 3.0
FPS = 5.0


def check(label: str, ok: bool, detail: str = "") -> bool:
    print(f"  [{'ok ' if ok else 'FAIL'}] {label}{(' - ' + detail) if detail else ''}")
    return ok


def layout_independent(spec: str) -> tuple[bool, str]:
    """Is every key in this hotkey matched by virtual key code rather than char?

    pynput canonicalises any key that produces a character *by* that character,
    so a letter hotkey silently stops matching the moment a non-latin keyboard
    layout is active. Keys written <like_this> are matched by vk and survive it.
    """
    chars = [key.char for key in keyboard.HotKey.parse(spec)
             if isinstance(key, keyboard.KeyCode) and key.char is not None]
    return not chars, ", ".join(repr(c) for c in chars)


def main() -> int:
    problems = osutil.check_permissions()
    if problems:
        for line in problems:
            print(line, file=sys.stderr)
        return 3

    osutil.enable_dpi_awareness()
    out = Path(tempfile.mkdtemp(prefix="ail_selftest_"))
    failures = 0

    settings = load_settings([])
    print(f"recording {DURATION:g}s at {FPS:g} fps into {out}")
    hwnd, window = osutil.window_info()
    config = RecorderConfig(base_output_dir=out, screenshot_freq=FPS, dedupe_screenshots=True)
    recorder = SessionRecorder(config, "self test / sanity check", hwnd, window)
    session_dir = recorder.start()

    # Synthetic input: the listeners only see real user input, and this test has
    # to be able to run unattended. These are raw screen coordinates; the CSV
    # should hold their frame-space equivalents.
    # _logical_size, not _source_size: pynput reports logical points, which on a
    # Retina Mac can be half the pixels the capture backend hands over.
    src_w, src_h = recorder._logical_size
    raw_x, raw_y = src_w - 240, src_h - 160
    expect_x, expect_y = recorder._to_frame(raw_x, raw_y)

    time.sleep(DURATION / 2)
    recorder._on_click(raw_x, raw_y, "Button.left", True)
    recorder._on_click(raw_x, raw_y, "Button.left", False)
    recorder._on_scroll(raw_x, raw_y, 0, -2)
    recorder._on_press("Key.ctrl")
    recorder._on_press("'s'")
    recorder._on_release("'s'")
    recorder._on_release("Key.ctrl")
    time.sleep(DURATION / 2)

    result = recorder.stop()
    counts = result.stats
    print(f"stopped after {result.duration:.2f}s: {dict(sorted(counts.items()))}")

    rows = list(csv.DictReader((session_dir / "events.csv").open(encoding="utf-8")))
    shots = sorted((session_dir / "screenshots").glob("*.png"))
    meta = json.loads((session_dir / "session.json").read_text(encoding="utf-8"))

    print("checks:")
    failures += not check("events.csv header", list(rows[0].keys()) == ["Timestamp", "EventType", "Data"]
                          if rows else False, f"{len(rows)} rows")
    failures += not check("screenshot files written", len(shots) >= 1, f"{len(shots)} png")
    failures += not check("screenshot rows reference real files",
                          all((session_dir / "screenshots" / r["Data"]).exists()
                              for r in rows if r["EventType"] == "screenshot"))

    expected_frames = DURATION * FPS
    frame_rows = sum(1 for r in rows if r["EventType"] == "screenshot")
    failures += not check("frame count close to fps * duration",
                          frame_rows >= expected_frames * 0.6,
                          f"{frame_rows} rows vs ~{expected_frames:.0f} expected")
    failures += not check("no frames dropped", counts.get("frames_dropped", 0) == 0,
                          f"{counts.get('frames_dropped', 0)} dropped")

    click = next((r for r in rows if r["EventType"] == "mouse_click"), None)
    failures += not check("click row present", click is not None)
    if click:
        # exactly the regexes src/dataset_exporter.py uses
        x = re.search(r"x=(\d+)", click["Data"])
        y = re.search(r"y=(\d+)", click["Data"])
        failures += not check("click parses with upstream regex", bool(x and y), click["Data"])
        failures += not check("button/pressed readable by upstream",
                              "button=Button.left" in click["Data"] and "pressed=True" in click["Data"])
        if x and y:
            got = (int(x.group(1)), int(y.group(1)))
            failures += not check("coordinates translated into frame space",
                                  got == (expect_x, expect_y),
                                  f"screen ({raw_x},{raw_y}) -> frame {got}, expected {(expect_x, expect_y)}")
            frame_w, frame_h = recorder._frame_size
            failures += not check("coordinates land inside the frame",
                                  0 <= got[0] < frame_w and 0 <= got[1] < frame_h,
                                  f"frame is {frame_w}x{frame_h}")

    key = next((r for r in rows if r["EventType"] == "key_press"), None)
    failures += not check("key row parses with upstream regex",
                          bool(key and re.search(r"key=(.+)", key["Data"])),
                          key["Data"] if key else "no key rows")

    win_row = next((r for r in rows if r["EventType"] == "window_change"), None)
    if win_row:
        info = json.loads(win_row["Data"])
        failures += not check("window_change schema",
                              set(info) == {"title", "process_name", "pid", "bounds"},
                              f"{info['process_name']} / {info['title'][:32]}")
    else:
        failures += not check("window_change row present", False)

    failures += not check("timestamps monotonic per stream",
                          all(float(a["Timestamp"]) <= float(b["Timestamp"])
                              for a, b in zip(rows, rows[1:])
                              if a["EventType"] == b["EventType"]))
    failures += not check("metadata describes the session",
                          meta["description"] == "self test / sanity check"
                          and meta["capture"]["audio"] is False
                          and meta["duration_seconds"] > 0)

    first_shot = Image.open(shots[0]) if shots else None
    failures += not check("saved frames match the recorded frame size",
                          bool(first_shot) and first_shot.size == recorder._frame_size,
                          f"{first_shot.size if first_shot else '-'} vs {recorder._frame_size}")
    failures += not check("metadata round-trips coordinates",
                          bool(first_shot) and abs(
                              (expect_x / meta["coordinates"]["scale"]["x"]
                               + meta["coordinates"]["origin"]["x"]) - raw_x) <= 2,
                          "frame -> screen within 2px")
    failures += not check("folder named after the description",
                          session_dir.name.startswith(slugify("self test / sanity check")),
                          session_dir.name)

    for label, spec in (("start/stop", settings["hotkey"]),
                        ("quit", settings["quit_hotkey"])):
        ok, offenders = layout_independent(spec)
        failures += not check(f"{label} hotkey survives a non-latin layout", ok,
                              f"{spec} -> matched by character: {offenders}" if offenders
                              else spec)

    # A 2x capture is the one geometry this machine cannot produce on demand --
    # mss asks CoreGraphics for nominal resolution -- so force the scale rather
    # than assume _to_frame() copes with it.
    real_capture_scale = recorder_module._capture_scale
    recorder_module._capture_scale = lambda sct, virtual: 2.0
    try:
        retina = SessionRecorder(config, "retina geometry")
        retina._resolve_geometry()
    finally:
        recorder_module._capture_scale = real_capture_scale

    log_w, log_h = retina._logical_size
    frame_w, frame_h = retina._frame_size
    corner = retina._to_frame(log_w - 1, log_h - 1)
    failures += not check("2x capture is measured as twice the point grid",
                          retina._source_size == (log_w * 2, log_h * 2),
                          f"{log_w}x{log_h} points -> {retina._source_size[0]}x"
                          f"{retina._source_size[1]} pixels -> frame {frame_w}x{frame_h}")
    failures += not check("2x capture puts the far corner inside the frame",
                          0 <= corner[0] < frame_w and 0 <= corner[1] < frame_h,
                          f"point ({log_w - 1},{log_h - 1}) -> frame {corner}")
    failures += not check("2x capture round-trips back to the point grid",
                          abs(corner[0] / retina._scale[0] + retina._origin[0]
                              - (log_w - 1)) <= 2)

    size_mb = sum(f.stat().st_size for f in session_dir.rglob("*")) / 1e6
    print(f"session size: {size_mb:.2f} MB for {result.duration:.1f}s "
          f"({size_mb / max(result.duration, 0.1) * 3600:.0f} MB/hour at this frame rate)")

    shutil.rmtree(out, ignore_errors=True)
    print("PASS" if not failures else f"{failures} CHECK(S) FAILED")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
