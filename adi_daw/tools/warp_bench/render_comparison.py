#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Export the saved Warp comparison projects through ADI's ordinary queue."""

import argparse
import csv
import hashlib
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile


MODES = {"re-pitch": "re-pitch", "beats": "beats", "complex-pro": "complexPro"}
RECEIPT_FIELDS = (
    "mode", "case", "source", "sample_rate_hz", "expected_frames", "actual_frames",
    "queue_wall_ms", "process_cpu_ms", "engine_revision",
)


def source_paths(kit, sources):
    paths = {}
    for entry in sources:
        path = kit / entry["audio"]
        with path.open("rb") as source_file:
            checksum = hashlib.file_digest(source_file, "sha256").hexdigest()
        if checksum != entry["sha256"]:
            raise ValueError(f"source hash differs from the manifest for {entry['id']}")
        paths[entry["id"]] = path
    return paths


def export_mode(renderer, kit, mode, cases, sources, engine_revision, environment):
    receipt_path = kit / f"adi-export-{mode}.csv"
    with receipt_path.open("x", encoding="utf-8", newline="") as receipt_file:
        writer = csv.writer(receipt_file)
        writer.writerow(RECEIPT_FIELDS)
        for case in cases:
            case_name = case["id"]
            first_tempo = case["bpm"] if case["clock"] == "constant" else case["start_bpm"]
            final_tempo = case["bpm"] if case["clock"] == "constant" else case["end_bpm"]
            expected_frames = case["target_frames"]
            for source_name, source_path in sources.items():
                project_path = kit / "projects" / mode / case_name / f"{source_name}.adi"
                output_path = kit / "adi" / mode / case_name / f"{source_name}.wav"
                command = [renderer, source_path, project_path, output_path, MODES[mode],
                           str(first_tempo), str(final_tempo), str(expected_frames)]
                completed = subprocess.run(command, env=environment, check=True,
                                           capture_output=True, text=True, timeout=180)
                timing = completed.stdout.strip().split(",")
                if (len(timing) != 5 or tuple(map(int, timing[:3])) != (48000, expected_frames, expected_frames)
                        or not all(math.isfinite(float(value)) and float(value) >= 0 for value in timing[3:])):
                    raise ValueError(f"invalid queue receipt for {mode}/{case_name}/{source_name}")
                writer.writerow((mode, case_name, source_name, *timing, engine_revision))
                receipt_file.flush()
                print(f"{mode}/{case_name}/{source_name} {expected_frames} frames, "
                      f"queue {timing[3]} ms wall, {timing[4]} ms process CPU", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kit", type=Path, help="directory containing the generated manifest.json")
    parser.add_argument("--renderer", type=Path, required=True, help="built adi_warp_compare_render executable")
    parser.add_argument("--mode", choices=tuple(MODES), help="export only this mode")
    parser.add_argument("--engine-revision", required=True, help="exact ADI source revision used to build the renderer")
    arguments = parser.parse_args()
    kit = arguments.kit.resolve()
    renderer = arguments.renderer.resolve(strict=True)
    manifest = json.loads((kit / "manifest.json").read_text(encoding="utf-8"))
    sources = source_paths(kit, manifest["sources"])
    modes = (arguments.mode,) if arguments.mode else MODES
    with tempfile.TemporaryDirectory(prefix="adi-warp-comparison-") as scratch:
        environment = {**os.environ, "ADI_HOME": str(Path(scratch) / "home")}
        for mode in modes:
            export_mode(renderer, kit, mode, manifest["tempo_cases"], sources,
                        arguments.engine_revision, environment)


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        raise SystemExit(f"ADI export failed ({error.returncode})\n{error.stderr}") from error
