# SPDX-License-Identifier: GPL-3.0-or-later
"""Usage: xvfb-run -a python3 run_read_only_save_probe.py ADI adi_ui_document_tests."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def wait_for_window(process, title, timeout=10):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f"ADI exited before showing {title!r}: {process.returncode}")
        result = subprocess.run(
            ["xdotool", "search", "--onlyvisible", "--all", "--pid", str(process.pid), "--name", title],
            capture_output=True, text=True, timeout=2,
        )
        if result.returncode == 0 and result.stdout.strip():
            return result.stdout.splitlines()[0]
        time.sleep(0.05)
    raise RuntimeError(f"ADI did not show a window matching {title!r}")


def main(app, fixture):
    with tempfile.TemporaryDirectory(prefix="adi-read-only-save-") as folder:
        directory = Path(folder)
        project = directory / "Protected.adi"
        home = directory / "home"
        home.mkdir()
        environment = {**os.environ, "ADI_HOME": str(home)}
        subprocess.run([fixture, "--fixture", project], env=environment, check=True, timeout=30)
        project.chmod(0o444)
        if os.access(project, os.W_OK):
            raise RuntimeError("Run as a user that cannot write the protected fixture")
        process = subprocess.Popen([app, "--control-test", "--no-audio", project], env=environment)
        try:
            window = wait_for_window(process, "^ADI - Protected$", timeout=30)
            subprocess.run(["xdotool", "windowfocus", "--sync", window], check=True, timeout=2)
            subprocess.run(["xdotool", "key", "--clearmodifiers", "ctrl+s"], check=True, timeout=2)
            dialog = wait_for_window(process, "^(Save ADI project as|Take Snapshot)$")
            actual = subprocess.check_output(["xdotool", "getwindowname", dialog], text=True, timeout=2).strip()
            if actual != "Save ADI project as":
                raise RuntimeError(f"Ctrl+S on a read-only project opened {actual!r} instead of Save As")
            print("PASS: Ctrl+S on a read-only project opens Save As")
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
