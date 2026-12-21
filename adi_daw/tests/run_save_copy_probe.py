# SPDX-License-Identifier: GPL-3.0-or-later
"""Usage: xvfb-run -a python3 run_save_copy_probe.py ADI adi_ui_document_tests (xdotool and ImageMagick)."""

import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import time

from run_read_only_save_probe import wait_for_window


def window_image(window):
    # DF-E133: JUCE centres a 400 + 160 (CopyHistoryChoice) by 500 chooser.
    # Against the entire painted project its redraw can fall below 5%.
    return subprocess.check_output(
        ["import", "-window", window, "-gravity", "Center", "-crop", "560x500+0+0",
         "+repage", "-resize", "80x60!", "-depth", "8", "gray:-"], timeout=5
    )


def main(app, fixture):
    with tempfile.TemporaryDirectory(prefix="adi-save-copy-") as name:
        directory = Path(name)
        source = directory / "Song.v1.adi"
        copy = directory / "Song.v1 Copy.adi"
        home = directory / "home"
        settings = home / "config" / "ADI" / "settings.json"
        settings.parent.mkdir(parents=True)
        settings.write_text(json.dumps({"schema": 1, "app": "ADI", "values": {
            "shortcuts.overrides": {"file.save-copy": ["Cmd+Alt+Shift+J"]}
        }}), encoding="utf-8")
        env = {**os.environ, "ADI_HOME": str(home)}
        subprocess.run([fixture, "--fixture", source], env=env, check=True, timeout=30)
        process = subprocess.Popen([app, "--control-test", "--no-audio", source], env=env)
        try:
            window = wait_for_window(process, r"^ADI - Song\.v1$", timeout=30)
            subprocess.run(["xdotool", "windowfocus", "--sync", window], check=True, timeout=2)
            # X can map a blank window before ADI paints. Its first paint is not a chooser.
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline and process.poll() is None:
                before = window_image(window)
                if max(before) - min(before) > 15:
                    break
                time.sleep(0.05)
            else:
                raise RuntimeError("the project window did not paint")
            subprocess.run(["xdotool", "key", "--clearmodifiers", "ctrl+alt+shift+j"], check=True, timeout=2)
            # JUCE presents this chooser inside the project window. Wait for its redraw before pressing Enter.
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline and process.poll() is None:
                current = window_image(window)
                if sum(abs(a - b) > 15 for a, b in zip(before, current)) > len(before) // 20:
                    break
                time.sleep(0.05)
            else:
                raise RuntimeError("the Save a Copy chooser did not open over the project")
            subprocess.run(["xdotool", "key", "--clearmodifiers", "Return"], check=True, timeout=2)
            deadline = time.monotonic() + 10
            while not copy.is_file() and time.monotonic() < deadline and process.poll() is None:
                time.sleep(0.05)
            if not copy.is_file():
                raise RuntimeError("SC-667: accepting the suggested name did not create Song.v1 Copy.adi beside the song")
            with sqlite3.connect(copy) as saved:
                if saved.execute("SELECT id FROM project").fetchone() is None:
                    raise RuntimeError("the saved copy has no project")
            if wait_for_window(process, r"^ADI - Song\.v1$") != window:
                raise RuntimeError("Save a Copy switched away from the open song")
            print("PASS SC-667: accepting Save a Copy creates Song.v1 Copy alongside the open song")
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()


if __name__ == "__main__":
    main(*(str(Path(arg).resolve()) for arg in sys.argv[1:]))
