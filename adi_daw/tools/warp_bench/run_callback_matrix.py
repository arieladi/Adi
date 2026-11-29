#!/usr/bin/env python3
"""Run ordinary ADI engine callbacks over already-built comparison projects."""

import argparse
import csv
import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def component(value):
    if not isinstance(value, str) or not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9_.-]*", value):
        raise ValueError(f"Invalid comparison identifier {value!r}")
    return value


def project_rows(kit, modes, smoke):
    with (kit / "manifest.json").open(encoding="utf-8") as manifest:
        data = json.load(manifest)
    if data["source_sample_rate_hz"] != 48000 or data["source_beats"] != 16:
        raise ValueError("This comparison requires 48 kHz and 16 source quarters")
    choices = modes or sorted(path.name for path in (kit / "projects").iterdir() if path.is_dir())
    if not choices:
        raise ValueError("No built comparison mode is available")
    selected = []
    missing = []
    for mode_name in dict.fromkeys(map(component, choices)):
        for case in data["tempo_cases"]:
            case_name = component(case["id"])
            beat_frames = case["beat_frames"]
            if len(beat_frames) != 17 or beat_frames[0] != 0 or beat_frames[-1] != case["target_frames"]:
                raise ValueError(f"Invalid sample geometry for {case_name}")
            if any(before >= after for before, after in zip(beat_frames, beat_frames[1:])):
                raise ValueError(f"Nonincreasing sample geometry for {case_name}")
            expected = beat_frames[1] if smoke else case["target_frames"]
            for source in data["sources"]:
                source_name = component(source["id"])
                path = kit / "projects" / mode_name / case_name / (source_name + ".adi")
                if path.is_file():
                    selected.append((mode_name, case_name, source_name, expected, path))
                else:
                    missing.append(path)
    if missing and not smoke:
        raise ValueError(f"Paced run requires all selected projects. Missing {len(missing)} including {missing[0]}")
    if missing:
        print(f"Smoke will use {len(selected)} available projects. {len(missing)} have not been built.", file=sys.stderr)
    if not selected:
        raise ValueError("No selected comparison project can be opened")
    return selected


def read_receipt(result, key, expected, block):
    input_csv = csv.DictReader(io.StringIO(result.stdout))
    rows = list(input_csv)
    if len(rows) != 1 or not input_csv.fieldnames:
        raise ValueError(f"{key}: callback runner did not return exactly one receipt")
    row = rows[0]
    receipt_key = row["mode"], row["case"], row["source"]
    if receipt_key != key or row["host"] != "adi" or row["sample_rate_hz"] != "48000":
        raise ValueError(f"{key}: callback runner returned mismatched receipt metadata")
    if int(row["clock_span_frames"]) != expected or int(row["buffer_frames"]) != block:
        raise ValueError(f"{key}: callback receipt geometry disagrees with the manifest")
    return input_csv.fieldnames, row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kit", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--mode", action="append")
    parser.add_argument("--smoke", action="store_true")
    parser.add_argument("--wait-for-warp", action="store_true",
                        help="Finish Warp processor preparation before submitting normal Play")
    parser.add_argument("--prime-start-pages", action="store_true",
                        help="Prime the initial read-ahead on the stopped owner before Play")
    parser.add_argument("--block", type=int, default=512)
    parser.add_argument("--repeats", type=int, default=1)
    parser.add_argument("--host-version", required=True)
    runner_name = "adi_warp_callback_receipt.exe" if os.name == "nt" else "adi_warp_callback_receipt"
    parser.add_argument("--runner", type=Path, default=Path(__file__).with_name(runner_name))
    options = parser.parse_args()
    if not 1 <= options.block <= 4096 or not 1 <= options.repeats <= 10:
        parser.error("block must be 1–4096 and repeats must be 1–10")
    selected = project_rows(options.kit.resolve(), options.mode, options.smoke)
    options.output.parent.mkdir(parents=True, exist_ok=True)
    total = len(selected) * options.repeats
    completed = 0
    captured = 0
    failures = []
    receipt_fields = None
    writer = None
    with tempfile.TemporaryDirectory(prefix="adi-warp-callback-home-") as home, options.output.open(
        "w", encoding="utf-8", newline=""
    ) as output:
        env = {**os.environ, "ADI_HOME": home}
        for repeat in range(1, options.repeats + 1):
            for mode, case, source, expected, project in selected:
                key = mode, case, source
                args = [
                    str(options.runner.resolve()), str(project), *key, "--block", str(options.block),
                    "--expected-frames", str(expected), "--repeat", str(repeat),
                    "--host-version", options.host_version,
                ]
                if options.smoke:
                    args += ["--quarters", "1", "--smoke"]
                if options.wait_for_warp:
                    args.append("--wait-for-warp")
                if options.prime_start_pages:
                    args.append("--prime-start-pages")
                try:
                    result = subprocess.run(args, capture_output=True, text=True, encoding="utf-8",
                                            env=env, timeout=expected / 48000 + 55, check=False)
                    if result.returncode and not result.stdout:
                        raise ValueError(result.stderr.strip() or f"Callback runner exit {result.returncode}")
                    fields, row = read_receipt(result, key, expected, options.block)
                    if writer is None:
                        receipt_fields = fields
                        writer = csv.DictWriter(output, fieldnames=fields)
                        writer.writeheader()
                    elif fields != receipt_fields:
                        raise ValueError("Callback receipt columns changed between cases")
                    writer.writerow(row)
                    output.flush()
                    captured += 1
                    if result.returncode:
                        raise ValueError(result.stderr.strip() or f"Callback runner exit {result.returncode}")
                    completed += 1
                    print(f"{completed}/{total} {mode}/{case}/{source}, repeat {repeat}, "
                          f"graph {row['graph_pdc_frames']} frames, missing source frames {row['underruns']}",
                          file=sys.stderr, flush=True)
                except (ValueError, subprocess.TimeoutExpired) as error:
                    failures.append((key, repeat, str(error)))
                    print(f"FAILED {mode}/{case}/{source}, repeat {repeat}. {error}", file=sys.stderr, flush=True)
    print(f"{completed}/{total} cases completed, {captured} callback receipts in {options.output}", file=sys.stderr)
    if failures:
        print(f"{len(failures)} failed cases", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError) as error:
        print(f"adi warp callback matrix: {error}", file=sys.stderr)
        sys.exit(1)
